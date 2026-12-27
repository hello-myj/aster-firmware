#include "aster_power.h"
#include <zephyr/sys/util.h>
/* SPDX-License-Identifier: MIT */
#include "aster_app_mgr.h"
#include "aster_perms.h"
#include "aster_storage.h"
#include "aster_versions.h"
#include "aster_sysinfo.h"
#include "aster_kv.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(aster_app_mgr, LOG_LEVEL_INF);

static K_MUTEX_DEFINE(files_lock);

void aster_app_mgr_files_lock(void)
{
	k_mutex_lock(&files_lock, K_FOREVER);
}

void aster_app_mgr_files_unlock(void)
{
	k_mutex_unlock(&files_lock);
}

static aster_app_rec_t recs[ASTER_APP_MAX_RECS] __attribute__((section(".ext_ram.bss.app_recs")));
static int nrecs;
static uint32_t registry_generation;

/* Protects recs[]/nrecs. Written by the ASTER worker thread (set_state /
 * note_start / note_mem / clear_aot, driven by the runtime) and by the
 * shell (scan / install / uninstall); read by the shell, the launcher and
 * the appmgr natives. No ISR touches the registry and no holder runs with
 * interrupts locked -- scan and uninstall do file I/O while holding it --
 * so a mutex, not a spinlock, is the right primitive.
 * Lock order: app_lock (aster_runtime.c) -> reg_lock. Nothing here reaches
 * back into the runtime while holding reg_lock, so the order is never
 * inverted. */
static K_MUTEX_DEFINE(reg_lock);

/* Registry-change hook (e.g. the UI's resident system-font builder). Runs
 * on the caller thread right after the record list changed; must be fast
 * (flag it, do the work on the UI thread) and must not re-enter. */
static void (*s_change_cb)(void);

void aster_app_mgr_set_change_cb(void (*cb)(void))
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	s_change_cb = cb;
	k_mutex_unlock(&reg_lock);
}

/* recs[] lookup; the caller holds reg_lock. */
static aster_app_rec_t *find_mut(const char *id)
{
	for (int i = 0; i < nrecs; i++) {
		if (strcmp(recs[i].id, id) == 0) {
			return &recs[i];
		}
	}
	return NULL;
}

bool aster_app_mgr_is_live(const char *id)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	bool live = false;
	for (int i = 0; i < nrecs; i++) {
		if ((!id || strcmp(recs[i].id, id) == 0) &&
		    (recs[i].state == ASTER_APP_STATE_RUNNING ||
		     recs[i].state == ASTER_APP_STATE_PAUSED)) {
			live = true;
			break;
		}
	}
	k_mutex_unlock(&reg_lock);
	return live;
}

bool aster_app_mgr_code_slot(const char *id, int *slot)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	aster_app_rec_t *r = find_mut(id);
	bool found = r != NULL;
	if (found) {
		*slot = r->code_slot;
	}
	k_mutex_unlock(&reg_lock);
	return found;
}

int aster_app_mgr_init(void)
{
	nrecs = 0;
	return aster_app_mgr_scan();
}

static int read_manifest_at(const char *dir, char *buf, size_t n)
{
	char path[160];
	struct fs_dirent st;
	if (snprintf(path, sizeof(path), "%s/manifest.json", dir) >= (int)sizeof(path)) {
		return -ENAMETOOLONG;
	}
	int err = fs_stat(path, &st);
	if (err)
		return err;
	if (st.type != FS_DIR_ENTRY_FILE || st.size == 0 || st.size >= n) {
		return -EBADMSG;
	}
	struct fs_file_t f;
	fs_file_t_init(&f);
	err = fs_open(&f, path, FS_O_READ);
	if (err) {
		return err;
	}
	err = fs_read(&f, buf, st.size);
	int close = fs_close(&f);
	if (err < 0 || (size_t)err != st.size || close) {
		return -EIO;
	}
	buf[err] = 0;
	return 0;
}

static int read_manifest_for(const char *id, char *buf, size_t n)
{
	char dir[128];
	int err = aster_storage_app_code_dir(dir, sizeof(dir), id);
	return err ? -1 : read_manifest_at(dir, buf, n);
}

/* Record fields the runtime owns: it is the only writer of state /
 * last_error / start_count / started_at / peak_mem (set_state, note_start,
 * note_mem). A rescan rebuilds a record from what is on disk and must carry
 * these over for the app it is still running. */
struct live_snap {
	char id[64];
	aster_app_state_t state;
	uint32_t last_error;
	uint32_t start_count;
	uint64_t started_at;
	uint32_t peak_mem;
	int code_slot;
};

static void snap_take(struct live_snap *s, const aster_app_rec_t *r)
{
	/* Exact copy, not snprintf("%s"): id is the FIRST member of
	 * aster_app_rec_t, so gcc cannot bound a string read that starts at
	 * offset 0 of recs[16] and warns about a 4224-byte one
	 * (-Wformat-truncation), which no NUL-terminated id can produce.
	 * The scan already refuses dir names >= sizeof(id) (see below), and
	 * the trailing byte forces termination regardless. */
	memcpy(s->id, r->id, sizeof(s->id));
	s->id[sizeof(s->id) - 1] = '\0';
	s->state = r->state;
	s->last_error = r->last_error;
	s->start_count = r->start_count;
	s->started_at = r->started_at;
	s->peak_mem = r->peak_mem;
	s->code_slot = r->code_slot;
}

static void snap_apply(const struct live_snap *s, aster_app_rec_t *r)
{
	r->state = s->state;
	r->last_error = s->last_error;
	r->start_count = s->start_count;
	r->started_at = s->started_at;
	r->peak_mem = s->peak_mem;
	r->code_slot = s->code_slot;
}

static bool manifest_matches(const char *json, const char *id)
{
	char owner[64];
	return aster_pkg_read_id(json, owner) && !strcmp(owner, id);
}

int aster_app_mgr_scan(void)
{
	aster_app_mgr_files_lock();
	struct fs_dir_t dir;
	fs_dir_t_init(&dir);

	k_mutex_lock(&reg_lock, K_FOREVER);

	int err = fs_opendir(&dir, ASTER_APPS_DIR);
	if (err) {
		/* keep the previous list: a transient FS error must not make
		 * the running app vanish from the registry */
		k_mutex_unlock(&reg_lock);
		aster_app_mgr_files_unlock();
		return err;
	}

	/* Rebuilding from disk must not post the app the runtime is running as
	 * STOPPED: uninstall (which would then delete a live app's directory)
	 * and start's EBUSY check both key off that state. The record state is
	 * already the runtime's view of liveness (it is the only writer of
	 * RUNNING/PAUSED), so snapshot what it owns and re-apply it to the
	 * rebuilt record with the same id. V1 runs one app at a time, so at
	 * most one record can be live. */
	struct live_snap snap;
	bool have_snap = false;

	for (int i = 0; i < nrecs; i++) {
		if (recs[i].state == ASTER_APP_STATE_RUNNING ||
		    recs[i].state == ASTER_APP_STATE_PAUSED) {
			snap_take(&snap, &recs[i]);
			have_snap = true;
		}
	}

	/* Every rebuild invalidates in-flight payloads. A package with the same
	 * ID and version may have been installed in the other code slot. */
	if (!++registry_generation)
		++registry_generation;
	nrecs = 0;

	struct fs_dirent ent;
	/* must match read_manifest below and install's writer, or an app that
	 * installs cleanly disappears here -- see ASTER_MANIFEST_MAX */
	char jbuf[ASTER_MANIFEST_MAX];
	while (fs_readdir(&dir, &ent) == 0 && ent.name[0] && nrecs < ASTER_APP_MAX_RECS) {
		if (ent.type != FS_DIR_ENTRY_DIR || !memchr(ent.name, 0, sizeof(ent.name)) ||
		    !aster_pkg_id_valid(ent.name)) {
			continue;
		}
		char base[128], code_dir[128];
		struct aster_version selected;
		aster_storage_app_dir(base, sizeof(base), ent.name);
		int select_error;
		if (have_snap && strcmp(ent.name, snap.id) == 0) {
			selected.slot = snap.code_slot;
			select_error = 0;
		} else {
			select_error = aster_versions_find(base, &selected);
		}
		if (select_error == -ENOENT) {
			/* A retained data directory is expected after uninstall. */
			continue;
		}
		if (select_error ||
		    aster_versions_dir(code_dir, sizeof(code_dir), base, selected.slot) ||
		    read_manifest_at(code_dir, jbuf, sizeof(jbuf)) != 0 ||
		    !manifest_matches(jbuf, ent.name)) {
			/* Not an app as far as we can tell -- but "unreadable
			 * manifest" and "was never an app" are different things, and
			 * the install path is the only writer. A manifest too large
			 * for this buffer, or truncated by a failed install, makes a
			 * package that is fully on disk yet never appears. Skipping
			 * in silence is what kept that invisible; the bound here and
			 * the one in aster_pkg_install_file must stay consistent. */
			LOG_WRN("app dir %s: unreadable or mismatched manifest, skipped", ent.name);
			continue;
		}
		aster_app_rec_t *r = &recs[nrecs++];
		memset(r, 0, sizeof(*r));
		r->state = ASTER_APP_STATE_STOPPED;
		r->code_slot = selected.slot;
		r->generation = registry_generation;
		/* Explicit, because 0 is ASTER_ORIENT_PORTRAIT: the memset above
		 * would otherwise make every app in the list ask for portrait. */
		r->want_orientation = ASTER_ORIENT_ANY;
		if (strlen(ent.name) >= sizeof(r->id)) {
			nrecs--; /* id too long to track; skip */
			continue;
		}
		memcpy(r->id, ent.name, strlen(ent.name) + 1);
		aster_json_str(jbuf, "name", r->name, sizeof(r->name));
		aster_pkg_read_description(jbuf, r->description);
		aster_json_str(jbuf, "version", r->version, sizeof(r->version));
		aster_json_str(jbuf, "entry", r->entry, sizeof(r->entry));
		char minimum[ASTER_ABI_TEXT_SIZE] = {0}, target[ASTER_ABI_TEXT_SIZE] = {0};
		aster_json_str(jbuf, "abi_min", minimum, sizeof(minimum));
		aster_json_str(jbuf, "abi_target", target, sizeof(target));
		r->abi_compatible = aster_pkg_abi_allowed(ASTER_ABI_VERSION, minimum, target);
		uint32_t v;
		if (aster_json_u32(jbuf, "mem_initial", &v) == 0)
			r->mem_initial = v;
		if (aster_json_u32(jbuf, "mem_max", &v) == 0)
			r->mem_max = v;
		if (aster_json_u32(jbuf, "mem_stack", &v) == 0)
			r->mem_stack = v;
		if (aster_json_u32(jbuf, "mem_heap", &v) == 0)
			r->mem_heap = v;
		if (aster_json_u32(jbuf, "aot", &v) == 0)
			r->has_aot = v != 0;
		/* quote-delimited key match, so "aot" above cannot pick this up.
		 * No cast: the id is 32 bits on both sides (it was a uint8_t
		 * here, which turned target 999 into 231 by the time `app info`
		 * printed it). */
		if (aster_json_u32(jbuf, "aot_skip", &v) == 0)
			r->aot_skip = v;
		/* permission mask (ABI 1.2 enforcement); packed at scan so the
		 * runtime gate never touches the FS at call time */
		char boards[8][40];
		int board_count = aster_pkg_read_boards(jbuf, boards);
		r->unsupported_board = !aster_pkg_board_allowed(boards, board_count, CONFIG_ASTER_BOARD_ID);
		char names[ASTER_MAX_PERMISSIONS][24];
		int required = aster_pkg_read_requires(jbuf, names);
		r->required_features = aster_pkg_required_mask(names, required);
		int pn = aster_pkg_read_permissions(jbuf, names);
		if (pn < 0) {
			nrecs--;
			continue;
		}
		r->perm_mask = aster_perm_mask(names, (uint32_t)pn);
		if (aster_pkg_read_handlers(jbuf, r->perm_mask, &r->handlers)) {
			nrecs--;
			continue;
		}
		if (!r->name[0]) {
			strncpy(r->name, r->id, sizeof(r->name) - 1);
		}
		/* sanity: an executable image must exist on disk. Mirror ctx_load's
		 * fallback: prefer the AOT image, but a missing app.aot is not
		 * fatal as long as app.wasm is present (interpreter path). */
		char path[192];
		int have = 0;
		if (r->has_aot && IS_ENABLED(CONFIG_ASTER_AOT)) {
			snprintf(path, sizeof(path), "%s/app.aot", code_dir);
			have = fs_stat(path, &ent) == 0;
		}
		if (!have) {
			snprintf(path, sizeof(path), "%s/app.wasm", code_dir);
			have = fs_stat(path, &ent) == 0;
			if (have) {
				r->has_aot = false; /* fall back to wasm image */
			}
		}
		if (!have) {
			nrecs--;
		} else {
			char cat[16];
			char orient[16];
			struct fs_dirent st;

			if (aster_json_str(jbuf, "category", cat, sizeof(cat)) >= 0) {
				aster_pkg_norm_category(cat, r->category, sizeof(r->category));
			}
			if (aster_json_str(jbuf, "orientation", orient, sizeof(orient)) >= 0) {
				r->want_orientation = aster_pkg_norm_orientation(orient);
			}
			snprintf(path, sizeof(path), "%s/icon.bin", code_dir);
			r->has_icon = fs_stat(path, &st) == 0 && st.type == FS_DIR_ENTRY_FILE &&
			              st.size >= 16;
		}
	}
	fs_closedir(&dir);

	if (have_snap) {
		aster_app_rec_t *r = find_mut(snap.id);
		if (r) {
			snap_apply(&snap, r);
		}
	}

	int n = nrecs;
	void (*cb)(void) = s_change_cb;
	k_mutex_unlock(&reg_lock);

	aster_app_mgr_files_unlock();

	/* fire the hook unlocked: it must not re-enter (see the header) and a
	 * lock held here would make any such call a self-deadlock */
	if (cb) {
		cb();
	}
	return n;
}

int aster_app_mgr_count(void)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	int n = nrecs;
	k_mutex_unlock(&reg_lock);
	return n;
}

const aster_app_rec_t *aster_app_mgr_get(int idx)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	const aster_app_rec_t *r = (idx < 0 || idx >= nrecs) ? NULL : &recs[idx];
	k_mutex_unlock(&reg_lock);
	return r;
}

/* Borrowed pointer (see aster_app_mgr_find in the header): the lock only
 * makes the lookup atomic -- the record itself is neither refcounted nor
 * pinned, and the next scan/install/uninstall may move or reuse this slot.
 * Callers must copy what they need before returning to a long-lived
 * reference, or hold no record across a registry change. */
const aster_app_rec_t *aster_app_mgr_find(const char *id)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	const aster_app_rec_t *r = find_mut(id);
	k_mutex_unlock(&reg_lock);
	return r;
}

static int power_guarded_install(const char *src_path)
{
	/* Keep version selection and the cached registry metadata coherent with
	 * launch. A failed commit may still leave a complete, readable new record
	 * (e.g. close failed after write), so refresh on failure as well. */
	aster_app_mgr_files_lock();
	int err = aster_pkg_install_file(src_path);
	if (!aster_app_mgr_is_live(NULL)) {
		int scanned = aster_app_mgr_scan();
		if (scanned < 0) {
			LOG_ERR("install: stage=commit operation=registry-scan result=%d", scanned);
			if (!err) {
				err = ASTER_EIO;
			}
		}
	}
	aster_app_mgr_files_unlock();
	return err;
}

static int rmrf(const char *path, bool keep_root)
{
	/* Walk untrusted nesting with a single iterator and a bounded path.
	 * A recursive walk would put one FAT directory handle on the task
	 * stack for every directory level. */
	char current[256];
	size_t root = strlen(path), used = root;
	if (root >= sizeof(current))
		return -ENAMETOOLONG;
	memcpy(current, path, root + 1);
	for (;;) {
		struct fs_dir_t dir;
		struct fs_dirent ent;
		fs_dir_t_init(&dir);
		int err = fs_opendir(&dir, current);
		if (err)
			return err;
		bool descend = false;
		while (!(err = fs_readdir(&dir, &ent)) && ent.name[0]) {
			const char *end = memchr(ent.name, 0, sizeof(ent.name));
			if (!end) {
				err = -ENAMETOOLONG;
				break;
			}
			size_t n = (size_t)(end - ent.name);
			if (n >= sizeof(current) - used - 1) {
				err = -ENAMETOOLONG;
				break;
			}
			/* A path component must not become a separator or a dot
			 * directory after FAT strips trailing dots and spaces. */
			if (!aster_fs_name_valid(ent.name) || strpbrk(ent.name, "/\\:") ||
			    ent.name[n - 1] == '.' ||
			    ent.name[n - 1] == ' ') {
				err = -EINVAL;
				break;
			}
			current[used] = '/';
			memcpy(current + used + 1, ent.name, n + 1);
			if (ent.type == FS_DIR_ENTRY_DIR) {
				used += n + 1;
				descend = true;
				break;
			}
			err = ent.type == FS_DIR_ENTRY_FILE ? fs_unlink(current) : -EINVAL;
			current[used] = 0;
			if (err)
				break;
		}
		int close = fs_closedir(&dir);
		if (err || close)
			return err ? err : close;
		if (descend)
			continue;
		if (used == root && keep_root)
			return 0;
		err = fs_unlink(current);
		if (err || used == root)
			return err;
		used = (size_t)(strrchr(current, '/') - current);
		current[used] = 0;
	}
}

/* Outside all guest-writable namespaces. Moving the installed manifest here
 * both retires the last launchable version and records who owns a retry. */
#define REMOVED_DIR ASTER_DIR "/.removed"

/* A case-insensitive FAT lookup can resolve a different spelling of a
 * sibling. Require the actual directory entry, including for retries. */
int aster_app_mgr_check_directory(const char *base, const char *id)
{
	if (!base || !aster_pkg_id_valid(id))
		return ASTER_EINVAL;
	char expected[128];
	aster_storage_app_dir(expected, sizeof(expected), id);
	if (strcmp(expected, base))
		return ASTER_EINVAL;
	struct fs_dir_t dir;
	struct fs_dirent ent;
	int err = fs_stat(base, &ent);
	if (err)
		return err == -ENOENT ? ASTER_ENOENT : ASTER_EIO;
	if (ent.type != FS_DIR_ENTRY_DIR)
		return ASTER_EINVAL;
	fs_dir_t_init(&dir);
	err = fs_opendir(&dir, ASTER_APPS_DIR);
	if (err)
		return ASTER_EIO;
	bool exact = false;
	while (!(err = fs_readdir(&dir, &ent)) && ent.name[0]) {
		if (!memchr(ent.name, 0, sizeof(ent.name))) {
			err = -ENAMETOOLONG;
			break;
		}
		if (ent.type == FS_DIR_ENTRY_DIR && !strcmp(ent.name, id)) {
			exact = true;
			break;
		}
	}
	if (fs_closedir(&dir) || err)
		return ASTER_EIO;
	return exact ? ASTER_OK : ASTER_EINVAL;
}

static int remove_part(const char *base, const char *leaf, bool tree)
{
	char path[160];
	int n = snprintf(path, sizeof(path), "%s/%s", base, leaf);
	if (n < 0 || n >= (int)sizeof(path))
		return -ENAMETOOLONG;
	struct fs_dirent st;
	int err = fs_stat(path, &st);
	if (err)
		return err == -ENOENT ? 0 : err;
	if (st.type != (tree ? FS_DIR_ENTRY_DIR : FS_DIR_ENTRY_FILE))
		return -EINVAL;
	return tree ? rmrf(path, false) : fs_unlink(path);
}

static int remove_empty(const char *path)
{
	struct fs_dir_t dir;
	struct fs_dirent ent;
	fs_dir_t_init(&dir);
	int err = fs_opendir(&dir, path);
	if (err)
		return err == -ENOENT ? 0 : err;
	err = fs_readdir(&dir, &ent);
	int close = fs_closedir(&dir);
	if (err || close)
		return err ? err : close;
	return ent.name[0] ? 0 : fs_unlink(path);
}

static int remove_program(const char *dir)
{
	static const char *const files[] = {
		"package.ast", "app.aot", "app.wasm", "icon.bin"
	};
	for (size_t i = 0; i < ARRAY_SIZE(files); ++i) {
		int err = remove_part(dir, files[i], false);
		if (err)
			return err;
	}
	return remove_part(dir, "assets", true);
}

static int clear_private_data(const char *base, bool installed)
{
	/* The old flat KV names can belong to more than one ID. Restrict
	 * cleanup to the exact per-app directories. Keep the installed roots
	 * so an interrupted clear cannot leave the application without /data. */
	static const char *const names[] = {"data", "cache", "kv"};
	for (size_t i = 0; i < ARRAY_SIZE(names); ++i) {
		char path[160];
		int n = snprintf(path, sizeof(path), "%s/%s", base, names[i]);
		if (n < 0 || n >= (int)sizeof(path))
			return ASTER_EINVAL;
		struct fs_dirent st;
		int err = fs_stat(path, &st);
		if (err == -ENOENT) {
			if (installed && i == 0 && aster_storage_mkdir_p(path))
				return ASTER_EIO;
			continue;
		}
		if (err || st.type != FS_DIR_ENTRY_DIR || rmrf(path, installed))
			return ASTER_EIO;
	}
	return ASTER_OK;
}

static int cleanup_uninstalled(const char *base, const char *removed, bool purge)
{
	int err = remove_part(base, ".active0", false);
	if (!err)
		err = remove_part(base, ".active1", false);
	for (int slot = 0; slot < 2 && !err; ++slot) {
		char dir[128];
		err = aster_versions_dir(dir, sizeof(dir), base, slot);
		if (!err)
			err = remove_program(dir);
		if (!err)
			err = remove_empty(dir);
	}
	if (!err)
		err = remove_program(base);
	if (err || !purge)
		return err;
	err = clear_private_data(base, false);
	if (err)
		return err;
	err = remove_empty(base);
	if (!err)
		err = remove_part(removed, "manifest.json", false);
	if (!err)
		err = remove_empty(removed);
	return err;
}

static int owned_manifest(const char *dir, const char *id)
{
	char json[ASTER_MANIFEST_MAX];
	int err = read_manifest_at(dir, json, sizeof(json));
	if (err == -ENOENT)
		return ASTER_ENOENT;
	if (err)
		return err == -EBADMSG ? ASTER_ECORRUPT : ASTER_EIO;
	uint32_t format, installed;
	if (aster_json_u32(json, "format", &format) || format != 1 ||
	    aster_json_u32(json, "installed", &installed) || installed != 1 ||
	    !manifest_matches(json, id))
		return ASTER_ECORRUPT;
	return ASTER_OK;
}

static int retire_manifest(const char *base, const char *removed, const char *id, int slot)
{
	char dir[128], from[160], to[160];
	if (aster_versions_dir(dir, sizeof(dir), base, slot))
		return ASTER_EINVAL;
	int err = owned_manifest(dir, id);
	if (err)
		return err;
	/* A valid later install always wins over an earlier retained receipt. */
	if (aster_storage_mkdir_p(removed))
		return ASTER_EIO;
	snprintf(from, sizeof(from), "%s/manifest.json", dir);
	snprintf(to, sizeof(to), "%s/manifest.json", removed);
	err = owned_manifest(removed, id);
	if (!err) {
		err = fs_unlink(to);
	} else if (err == ASTER_ENOENT) {
		err = 0;
	} else {
		return err;
	}
	/* Invalidate every fallback before the active manifest is retired.
	 * Interruption here must still leave the selected version intact. */
	if (!err && slot != 0)
		err = remove_part(base, ".active0", false);
	if (!err && slot != 1)
		err = remove_part(base, ".active1", false);
	for (int other = -1; other <= 1 && !err; ++other) {
		if (other == slot)
			continue;
		err = aster_versions_dir(dir, sizeof(dir), base, other);
		if (!err)
			err = remove_part(dir, "manifest.json", false);
		if (!err)
			err = remove_part(dir, ASTER_INSTALL_MARKER, false);
	}
	if (err)
		return ASTER_EIO;
	if (fs_rename(from, to)) {
		/* A failed rename can still have taken effect on media. */
		aster_app_mgr_scan();
		return ASTER_EIO;
	}
	return ASTER_OK;
}

enum app_change { UNINSTALL_ONLY, UNINSTALL_PURGE, CLEAR_DATA_ONLY };

static int app_change_locked(const char *id, enum app_change action, uint32_t generation)
{
	/* files_lock excludes launch reservations, installs and registry scans.
	 * Never hold reg_lock across a directory walk. */
	k_mutex_lock(&reg_lock, K_FOREVER);
	aster_app_rec_t *r = find_mut(id);
	if (generation && (!r || r->generation != generation)) {
		k_mutex_unlock(&reg_lock);
		return ASTER_ESTATE;
	}
	if (r && r->state != ASTER_APP_STATE_STOPPED && r->state != ASTER_APP_STATE_CRASHED) {
		k_mutex_unlock(&reg_lock);
		return ASTER_EBUSY;
	}
	int slot = r ? r->code_slot : -1;
	k_mutex_unlock(&reg_lock);
	if (!r && action == CLEAR_DATA_ONLY)
		return ASTER_ENOENT;

	char base[128], removed[128];
	aster_storage_app_dir(base, sizeof(base), id);
	snprintf(removed, sizeof(removed), "%s/%s", REMOVED_DIR, id);
	int err = aster_app_mgr_check_directory(base, id);
	if (err && (r || err != ASTER_ENOENT))
		return err;
	struct aster_version current;
	err = aster_versions_prepare(base, &current);
	if (r) {
		if (err || current.slot != slot)
			return err ? ASTER_EIO : ASTER_ESTATE;
		if (action == CLEAR_DATA_ONLY) {
			char dir[128];
			if (aster_versions_dir(dir, sizeof(dir), base, slot))
				return ASTER_EINVAL;
			err = owned_manifest(dir, id);
			return err ? err : clear_private_data(base, true);
		}
		err = retire_manifest(base, removed, id, slot);
		if (err)
			return err;
		k_mutex_lock(&reg_lock, K_FOREVER);
		int index = (int)(r - recs);
		--nrecs;
		memmove(r, r + 1, (size_t)(nrecs - index) * sizeof(*r));
		void (*cb)(void) = s_change_cb;
		k_mutex_unlock(&reg_lock);
		if (cb)
			cb();
	} else {
		if (!err)
			return ASTER_ESTATE;
		if (err != -ENOENT)
			return ASTER_EIO;
		err = owned_manifest(removed, id);
		if (err)
			return err;
		/* Every manifest was retired before the receipt was published.
		 * A new one, even in a damaged/incomplete slot, belongs to a
		 * later install. Never use an old receipt to delete it. */
		static const char *const metadata[] = {"manifest.json", ASTER_INSTALL_MARKER};
		for (int other = -1; other <= 1; ++other) {
			char dir[128], path[160];
			if (aster_versions_dir(dir, sizeof(dir), base, other))
				return ASTER_EINVAL;
			for (size_t i = 0; i < ARRAY_SIZE(metadata); ++i) {
				struct fs_dirent st;
				snprintf(path, sizeof(path), "%s/%s", dir, metadata[i]);
				err = fs_stat(path, &st);
				if (err != -ENOENT)
					return err ? ASTER_EIO : ASTER_ESTATE;
			}
		}
	}
	err = cleanup_uninstalled(base, removed, action == UNINSTALL_PURGE);
	if (err) {
		LOG_ERR("uninstall %s: %d", id, err);
		return ASTER_EIO;
	}
	LOG_INF("uninstalled %s", id);
	return ASTER_OK;
}

/* Serial callers publish progress only; the existing UI worker renders it. */
#include "aster_deploy.h"

static void serial_progress(void *context, aster_install_phase phase, uint64_t done, uint64_t total,
                            const char *file)
{
	(void)context;
	static const aster_deploy_phase phases[] = {ASTER_DEPLOY_CHECK, ASTER_DEPLOY_COPY,
	                                            ASTER_DEPLOY_SYNC, ASTER_DEPLOY_COMMIT,
	                                            ASTER_DEPLOY_COMMIT};
	if ((unsigned)phase < sizeof(phases) / sizeof(phases[0]))
		aster_deploy_update(phases[phase], done, total, file);
}

static int power_guarded_install_serial(const char *src_path, uint64_t *missing)
{
	aster_deploy_update(ASTER_DEPLOY_CHECK, 0, 0, missing ? NULL : src_path);
	aster_app_mgr_files_lock();
	int err;
#ifdef ASTER_SERIAL_REUSE
	if (missing)
		err = aster_pkg_install_reuse_progress(src_path, missing, serial_progress);
	else
#endif
		err = aster_pkg_install_bundle_progress(src_path, NULL, NULL, serial_progress, NULL);
	if (missing && *missing) {
		/* Only a cache lookup. No version changed or installation finished. */
		aster_app_mgr_files_unlock();
		aster_deploy_update(ASTER_DEPLOY_RECEIVED, 0, 0, NULL);
		return err;
	}
	if (!aster_app_mgr_is_live(NULL)) {
		int scanned = aster_app_mgr_scan();
		if (scanned < 0 && !err)
			err = ASTER_EIO;
	}
	aster_app_mgr_files_unlock();
	aster_deploy_finish(err);
	return err;
}

int aster_app_mgr_check_launch(const aster_app_rec_t *record)
{
	if (!record->abi_compatible) {
		LOG_WRN("Cannot start %s: ABI mismatch, rebuild the application", record->id);
		return ASTER_EABI;
	}
	if (record->unsupported_board) {
		LOG_WRN("Cannot start %s: supported_boards excludes %s", record->id, CONFIG_ASTER_BOARD_ID);
		return ASTER_ENOTSUP;
	}
	const char *missing = aster_pkg_missing_requirement(record->required_features,
	                                                  aster_sysinfo_has_feature);
	if (missing) {
		LOG_WRN("Cannot start %s: missing required capability %s", record->id, missing);
		return ASTER_ENOTSUP;
	}
	return ASTER_OK;
}

int aster_app_mgr_read_manifest(const char *id, aster_manifest_t *m)
{
	/* was 512: anything the writer produced between 512 and 831 bytes read
	 * back as ASTER_ENOENT for an app the scan had just listed successfully */
	char jbuf[ASTER_MANIFEST_MAX];

	if (read_manifest_for(id, jbuf, sizeof(jbuf)) != 0) {
		return ASTER_ENOENT;
	}
	memset(m, 0, sizeof(*m));
	/* not covered by the memset -- see ASTER_ORIENT_ANY */
	m->orientation = ASTER_ORIENT_ANY;
	strncpy(m->id, id, sizeof(m->id) - 1);
	aster_json_str(jbuf, "name", m->name, sizeof(m->name));
	aster_pkg_read_description(jbuf, m->description);
	aster_json_str(jbuf, "version", m->version, sizeof(m->version));
	/* normalized on-disk manifest has flattened abi_min/abi_target */
	aster_json_str(jbuf, "abi_min", m->abi_min, sizeof(m->abi_min));
	aster_json_str(jbuf, "abi_target", m->abi_target, sizeof(m->abi_target));
	uint32_t v;
	if (aster_json_u32(jbuf, "mem_initial", &v) == 0)
		m->mem_initial = v;
	if (aster_json_u32(jbuf, "mem_max", &v) == 0)
		m->mem_max = v;
	if (aster_json_u32(jbuf, "mem_stack", &v) == 0)
		m->mem_stack = v;
	if (aster_json_u32(jbuf, "mem_heap", &v) == 0)
		m->mem_heap = v;
	int boards = aster_pkg_read_boards(jbuf, m->supported_boards);
	int required = aster_pkg_read_requires(jbuf, m->requires);
	if (boards < 0 || required < 0)
		return ASTER_ECORRUPT;
	m->supported_boards_n = (uint32_t)boards;
	m->requires_n = (uint32_t)required;
	m->optional_n = aster_json_str_array(jbuf, "optional", m->optional, 8);
	int permissions = aster_pkg_read_permissions(jbuf, m->permissions);
	if (permissions < 0)
		return ASTER_ECORRUPT;
	m->permissions_n = (uint32_t)permissions;
	if (aster_pkg_read_handlers(jbuf, aster_perm_mask(m->permissions, permissions), &m->handlers))
		return ASTER_ECORRUPT;
	{
		char orient[16];

		if (aster_json_str(jbuf, "orientation", orient, sizeof(orient)) >= 0) {
			m->orientation = aster_pkg_norm_orientation(orient);
		}
	}
	return ASTER_OK;
}

void aster_app_mgr_clear_aot(const char *id)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	aster_app_rec_t *r = find_mut(id);
	if (r) {
		r->has_aot = false;
	}
	k_mutex_unlock(&reg_lock);
}

void aster_app_mgr_set_state(const char *id, aster_app_state_t st, uint32_t err)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	aster_app_rec_t *r = find_mut(id);
	if (!r) {
		k_mutex_unlock(&reg_lock);
		return;
	}
	r->state = st;
	r->last_error = err;
	if (st == ASTER_APP_STATE_STOPPED || st == ASTER_APP_STATE_CRASHED) {
		r->peak_mem = 0;
	}
	k_mutex_unlock(&reg_lock);
}

void aster_app_mgr_note_start(const char *id, uint64_t now_ms)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	aster_app_rec_t *r = find_mut(id);
	if (!r) {
		k_mutex_unlock(&reg_lock);
		return;
	}
	r->start_count++;
	r->started_at = now_ms;
	k_mutex_unlock(&reg_lock);
}

/* called once per frame by the running app: keep the critical section
 * (and the lock wait it can impose on the shell's scan/install) minimal */
void aster_app_mgr_note_mem(const char *id, uint32_t linear_bytes)
{
	k_mutex_lock(&reg_lock, K_FOREVER);
	aster_app_rec_t *r = find_mut(id);
	if (!r) {
		k_mutex_unlock(&reg_lock);
		return;
	}
	if (linear_bytes > r->peak_mem) {
		r->peak_mem = linear_bytes;
	}
	k_mutex_unlock(&reg_lock);
}

bool aster_app_mgr_snapshot(int index, aster_app_rec_t *out)
{
	if (!out)
		return false;
	k_mutex_lock(&reg_lock, K_FOREVER);
	bool found = index >= 0 && index < nrecs;
	if (found)
		*out = recs[index];
	k_mutex_unlock(&reg_lock);
	return found;
}

bool aster_app_mgr_find_snapshot(const char *id, aster_app_rec_t *out)
{
	if (!out || !id)
		return false;
	k_mutex_lock(&reg_lock, K_FOREVER);
	aster_app_rec_t *r = find_mut(id);
	if (r)
		*out = *r;
	k_mutex_unlock(&reg_lock);
	return r != NULL;
}

static struct {
	char owner[64], package[256], resources[256];
} pending_install;

int aster_app_mgr_queue_install(const char *owner, const char *package, const char *resources)
{
	if (!owner || !package || !resources || strlen(owner) >= 64 || strlen(package) >= 256 ||
	    strlen(resources) >= 256)
		return ASTER_EINVAL;
	aster_app_mgr_files_lock();
	int r = pending_install.owner[0] ? ASTER_EBUSY : 0;
	if (!r) {
		int initial = ASTER_EAGAIN;
		if (aster_app_kv_set(owner, "store.install.result", &initial, sizeof(initial))) {
			aster_app_mgr_files_unlock();
			return ASTER_EIO;
		}
		strcpy(pending_install.owner, owner);
		strcpy(pending_install.package, package);
		strcpy(pending_install.resources, resources);
	}
	aster_app_mgr_files_unlock();
	return r;
}

bool aster_app_mgr_finish_install(const char *owner, bool execute)
{
	return aster_app_mgr_finish_install_progress(owner, execute, NULL, NULL);
}

bool aster_app_mgr_finish_install_progress(const char *owner, bool execute,
                                           aster_install_progress_fn notify, void *context)
{
	aster_app_mgr_files_lock();
	if (!pending_install.owner[0] || strcmp(owner, pending_install.owner)) {
		aster_app_mgr_files_unlock();
		return false;
	}
	int r = execute ? aster_pkg_install_bundle_progress(pending_install.package,
	                                                    pending_install.resources, owner,
	                                                    notify, context)
	                : ASTER_ESTATE;
	int scanned = aster_app_mgr_scan();
	if (!r && scanned < 0)
		r = ASTER_EIO;
	(void)aster_app_kv_set(owner, "store.install.result", &r, sizeof(r));
	memset(&pending_install, 0, sizeof(pending_install));
	if (notify && !r)
		notify(context, ASTER_INSTALL_DONE, 0, 0, "");
	aster_app_mgr_files_unlock();
	return true;
}

/* A lease spans the complete transaction, including publication and rescan. */
int aster_app_mgr_install(const char *path)
{
	if (aster_power_activity_begin())
		return ASTER_EBUSY;
	int r = power_guarded_install(path);
	aster_power_activity_end();
	return r;
}

int aster_app_mgr_install_serial(const char *path)
{
	if (aster_power_activity_begin())
		return ASTER_EBUSY;
	int r = power_guarded_install_serial(path, NULL);
	aster_power_activity_end();
	return r;
}

#ifdef ASTER_SERIAL_REUSE
int aster_app_mgr_install_reuse(const char *digest, uint64_t *missing)
{
	if (!missing)
		return ASTER_EINVAL;
	*missing = 0;
	if (aster_power_activity_begin())
		return ASTER_EBUSY;
	int r = power_guarded_install_serial(digest, missing);
	aster_power_activity_end();
	return r;
}
#endif

static int manage_app(const char *id, enum app_change action, uint32_t generation)
{
	if (!aster_pkg_id_valid(id))
		return ASTER_EINVAL;
	if (aster_power_activity_begin())
		return ASTER_EBUSY;
	aster_app_mgr_files_lock();
	/* The caller may have borrowed recs[i].id, which compaction moves. */
	char owner[64];
	strcpy(owner, id);
	int r = !strcmp(pending_install.owner, owner) ? ASTER_EBUSY :
	        app_change_locked(owner, action, generation);
	aster_app_mgr_files_unlock();
	aster_power_activity_end();
	return r;
}

int aster_app_mgr_clear_data(const char *id, uint32_t generation)
{
	return manage_app(id, CLEAR_DATA_ONLY, generation);
}

int aster_app_mgr_uninstall_ex(const char *id, bool purge_data, uint32_t generation)
{
	return manage_app(id, purge_data ? UNINSTALL_PURGE : UNINSTALL_ONLY, generation);
}

int aster_app_mgr_uninstall(const char *id)
{
	return aster_app_mgr_uninstall_ex(id, false, 0);
}
