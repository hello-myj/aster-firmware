/* SPDX-License-Identifier: MIT
 * App Manager: registry, lifecycle, install/uninstall (design doc sec.45).
 * The runtime calls aster_app_mgr_set_state() to reflect transitions.
 */
#ifndef ASTER_APP_MGR_H
#define ASTER_APP_MGR_H

#include <stdint.h>
#include <stdbool.h>
#include "aster_pkg.h"

typedef enum {
	ASTER_APP_STATE_STOPPED = 0,
	ASTER_APP_STATE_RUNNING,
	ASTER_APP_STATE_PAUSED,
	ASTER_APP_STATE_CRASHED,
} aster_app_state_t;

typedef struct {
	char            id[64];
	char            name[40];
	char            description[ASTER_APP_DESCRIPTION_MAX];
	char            version[24];
	int             code_slot; /* -1 legacy; 0/1 immutable code generation */
	char            entry[48];   /* "app.wasm" or "app.aot" */
	bool            abi_compatible;
	uint32_t        mem_initial;
	uint32_t        mem_max;
	uint32_t        mem_stack;
	uint32_t        mem_heap;
	bool            has_aot;
	/* Package carried an AOT image for a DIFFERENT target, so install
	 * dropped it and the app runs interpreted. Holds that target id
	 * (ASTER_AOT_TARGET_*), 0 when there was nothing to skip. Without this
	 * the drop is invisible after the install log scrolls away: has_aot
	 * is merely false, which is also what a wasm-only package looks
	 * like.
	 *
	 * 32 bits, like the id it holds: this was a uint8_t, and the scan's
	 * cast made target 999 come back out of `aster app info` as 231 -- the
	 * report said "rebuild for 231", an id no package has. The manifest
	 * on disk was right all along; the field was the liar. */
	uint32_t        aot_skip;
	bool            has_icon;   /* install dir has icon.bin (ASTI) */
	char            category[16]; /* game / tool / system / empty */
	/* Orientation the package asked for (ASTER_ORIENT_x), or ASTER_ORIENT_ANY
	 * when it asked for none. NOT zero-initialisable: 0 is portrait, so a
	 * memset'd record would claim every app wants portrait. Scan sets this
	 * explicitly on every pass, which also means changing the manifest
	 * takes effect on the next scan rather than at the next boot. */
	int8_t          want_orientation;
	bool            unsupported_board;
	uint64_t        required_features;
	uint32_t        perm_mask;  /* ASTER_PERM_x (from manifest permissions[]) */
	aster_pkg_handlers_t handlers;
	uint32_t        generation; /* registry scan epoch, shared by all records */
	aster_app_state_t state;
	uint32_t        last_error;
	uint32_t        start_count;
	uint64_t        installed_at;
	uint64_t        started_at;
	uint32_t        peak_mem;    /* wasm linear memory bytes */
} aster_app_rec_t;

/* Installed APP records live in PSRAM; this does not increase the number
 * of concurrently running applications (CONFIG_ASTER_APP_MAX). */
#define ASTER_APP_MAX_RECS 64

int aster_app_mgr_check_launch(const aster_app_rec_t *record);
int  aster_app_mgr_init(void);
/* rescan /SD:/aster/apps. The runtime-owned fields (state, start counters) of
 * the app that is currently running survive the rescan: it must not be
 * reposted as STOPPED, or uninstall could delete a live app's directory. */
int  aster_app_mgr_scan(void);
int  aster_app_mgr_count(void);
/* Borrowed view of a record in the fixed recs[] array. The pointer is only
 * valid until the next scan()/install()/uninstall(): scan rewrites every
 * record and uninstall compacts the array, so no slot is pinned. Copy the
 * fields you need before such a call. The VM owns a per-launch snapshot. */
const aster_app_rec_t *aster_app_mgr_get(int idx);
const aster_app_rec_t *aster_app_mgr_find(const char *id);
/* Serialize code-version changes with launch reservations and uninstall.
 * Lock order: runtime app_lock -> files_lock -> registry reg_lock.
 * Never wait for guest execution while holding files_lock. */
void aster_app_mgr_files_lock(void);
void aster_app_mgr_files_unlock(void);
/* NULL asks whether any APP is live, including launch reservations. */
bool aster_app_mgr_is_live(const char *id);
/* Selected slot cached by scan; immutable until a serialized registry change. */
bool aster_app_mgr_code_slot(const char *id, int *slot);
/* Under files_lock: require the exact APP directory spelling on FAT.
 * ENOENT is a fresh install, EINVAL an invalid name or alias. */
int aster_app_mgr_check_directory(const char *base, const char *id);
int  aster_app_mgr_install(const char *src_path);
int aster_app_mgr_install_serial(const char *src_path);
#ifdef ASTER_SERIAL_REUSE
int aster_app_mgr_install_reuse(const char *digest, uint64_t *missing);
#endif
int aster_app_mgr_queue_install(const char *owner,const char *package,const char *resources);
/* Worker only, after STOPPED/cleanup; returns true when this owner's request
 * was consumed, including a cancelled request. Stores a durable result. */
bool aster_app_mgr_finish_install(const char *owner,bool execute);
bool aster_app_mgr_finish_install_progress(const char *owner,bool execute,aster_install_progress_fn notify,void *context);
/* Default uninstall retains private data, cache and per-app KV. A nonzero
 * generation pins a UI confirmation to the observed registry record.
 * Use generation zero for explicit CLI removal or retry by exact ID. */
int aster_app_mgr_uninstall_ex(const char *id, bool purge_data, uint32_t generation);
int aster_app_mgr_uninstall(const char *id);
/* System UI and trusted console only. Keep the installed program, both
 * code generations, and the registration. Never exposed to guests. */
int aster_app_mgr_clear_data(const char *id, uint32_t generation);
/* read manifest.json fields into rec (used by scan) */
int  aster_app_mgr_read_manifest(const char *id, aster_manifest_t *m);

/* runtime -> manager */
void aster_app_mgr_set_state(const char *id, aster_app_state_t st, uint32_t err);
void aster_app_mgr_note_start(const char *id, uint64_t now_ms);
void aster_app_mgr_note_mem(const char *id, uint32_t linear_bytes);

/* Registry-change hook: called on the caller thread right after scan/
 * install/uninstall change the record list (e.g. the UI's resident
 * system-font builder flags itself dirty here). One slot; set NULL to
 * clear. The callback must be quick and must not re-enter the manager. */
void aster_app_mgr_set_change_cb(void (*cb)(void));
/* downgrade the AOT preference at runtime (corrupt app.aot -> wasm fallback) */
void aster_app_mgr_clear_aot(const char *id);

/* Stable copies for ports with independent console and UI tasks. */
bool aster_app_mgr_snapshot(int index,aster_app_rec_t *out);
bool aster_app_mgr_find_snapshot(const char *id,aster_app_rec_t *out);

#endif
