#include "aster_network.h"
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
/* SPDX-License-Identifier: MIT
 * ASTER runtime core: WAMR integration + app event loop thread.
 */
#include "aster_runtime.h"
#include "aster_device.h"
#include "aster_power.h"
#include "aster_watchdog.h"
#include "aster_native.h"
#include "aster_mem.h"
#include "aster_storage.h"
#include "aster_sysinfo.h"
#include "aster_logring.h"
#include "aster_net_event.h"
#include "aster_platform.h"
#include "touch_ui.h"
#if IS_ENABLED(CONFIG_ASTER_LVGL)
#include "ui_font.h"
#include "font_sd.h"
#include "ui_gfx.h"
#include "ui_lvgl.h"
#include "install_progress.h"
#include "aster_deploy.h"
#include "aster_deploy_ui.h"
/* The sheet is not a launcher feature: it goes up over a running app too,
 * which is why these two are included even when CONFIG_ASTER_LAUNCHER_NATIVE
 * is off (they are not under that gate in firmware/ui/CMakeLists.txt). */
#include "gesture.h"
#include "qpanel.h"
#endif

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/multi_heap/shared_multi_heap.h>
#include <aster/aster.h>
#include "wasm_export.h"
#include <zephyr/dt-bindings/input/input-event-codes.h>

LOG_MODULE_REGISTER(aster_rt, LOG_LEVEL_INF);

/* Upper bound on one guest's linear memory, not a block reserved at boot.
 * The live ceiling is the smaller of this and the largest free external
 * block minus ASTER_WAMR_RESERVE. That remainder is the two panel fronts
 * a canvas allocates later (one frame each) plus a little heap-header
 * slack. A screenshot does not add to it: the grab compresses into a
 * temporary block, and if that allocation fails it streams the frame
 * already on the glass. */
#if DT_HAS_CHOSEN(zephyr_display)
#define ASTER_WAMR_FRAME_BYTES \
	(DT_PROP(DT_CHOSEN(zephyr_display), width) * DT_PROP(DT_CHOSEN(zephyr_display), height) * \
	 2u)
#else
#define ASTER_WAMR_FRAME_BYTES (240u * 320u * 2u)
#endif
#define ASTER_WAMR_RESERVE (2u * ASTER_WAMR_FRAME_BYTES + 4096u)

/* Prefix kept in front of every WAMR allocation so realloc can copy the
 * old size. 16 bytes so the payload stays aligned with aster_psram_alloc. */
struct wamr_blk {
	size_t size;
	uint8_t pad[16 - sizeof(size_t)];
	uint8_t data[];
};

static void *wamr_malloc(unsigned int size)
{
	struct wamr_blk *blk;

	if (size == 0) {
		return NULL;
	}
	blk = aster_psram_alloc(sizeof(*blk) + size);
	if (!blk) {
		return NULL;
	}
	blk->size = size;
	return blk->data;
}

static void wamr_free(void *ptr)
{
	struct wamr_blk *blk;

	if (!ptr) {
		return;
	}
	blk = (struct wamr_blk *)((uint8_t *)ptr - offsetof(struct wamr_blk, data));
	aster_psram_free(blk);
}

static void *wamr_realloc(void *ptr, unsigned int size)
{
	struct wamr_blk *blk;
	void *next;
	size_t keep;

	if (!ptr) {
		return wamr_malloc(size);
	}
	if (size == 0) {
		wamr_free(ptr);
		return NULL;
	}
	blk = (struct wamr_blk *)((uint8_t *)ptr - offsetof(struct wamr_blk, data));
	next = wamr_malloc(size);
	if (!next) {
		return NULL;
	}
	keep = blk->size < size ? blk->size : size;
	memcpy(next, ptr, keep);
	wamr_free(ptr);
	return next;
}

/* Largest block the external heap will hand out right now. Binary search,
 * so the guest cap tracks the real hole instead of a fixed probe ladder. */
static size_t wamr_largest_free(void)
{
	size_t lo = 0;
	size_t hi = 8u * 1024u * 1024u;

	while (hi - lo > 65536u) {
		size_t mid = ((lo + hi) / 2u) & ~(size_t)65535u;
		void *p;

		if (mid <= lo) {
			break;
		}
		p = shared_multi_heap_aligned_alloc(SMH_REG_ATTR_EXTERNAL, 16, mid);
		if (p) {
			shared_multi_heap_free(p);
			lo = mid;
		} else {
			hi = mid;
		}
	}
	return lo;
}

static uint32_t wamr_guest_pages(void)
{
	size_t hole = wamr_largest_free();
	size_t budget = hole > ASTER_WAMR_RESERVE ? hole - ASTER_WAMR_RESERVE : 0;
	size_t cap = CONFIG_ASTER_WAMR_HEAP_SIZE;

	if (budget > cap) {
		budget = cap;
	}
	return (uint32_t)(budget / 65536u);
}

static bool runtime_inited;

/* single running app (V1) */
static aster_app_ctx_t *current;
static struct k_mutex app_lock; /* serialize start/stop vs shell */

#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_NATIVE)
#include "launcher/launcher.h"
#endif

/* ABI 1.2 launch policy: deferred relaunch (handoff target / home UI).
 * Launched from the system workqueue because the app worker cannot
 * hand itself a new app (aster_app_start waits on worker sems). */
static struct k_work relaunch_work;
static char relaunch_id[64];
static void relaunch_fn(struct k_work *w);
static void relaunch_policy_after(const char *exited_id);

/* one persistent worker thread executes ALL wasm work (V1: single app).
 * WAMR exec_env is thread-bound; keeping load/init/start/event-loop/stop/
 * teardown on one thread avoids per-launch races and guarantees the
 * self-exit / trap paths always reclaim `current`. */
static struct k_thread app_thread_obj;
static aster_app_ctx_t *worker_pending; /* ctx handed to the worker */
static int worker_result;               /* start result, valid after worker_ready */
static struct k_sem worker_go;          /* given by aster_app_start */
static struct k_sem worker_ready;       /* given when start resolved (ok/err) */
static struct k_sem worker_done;        /* given when app fully torn down */
static atomic_t worker_sync_start;      /* only synchronous callers await ready */

static atomic_t display_mode_request = ATOMIC_INIT(-1);

int aster_runtime_display_mode_request(enum aster_display_mode mode)
{
	if (mode < ASTER_DISPLAY_MODE_HEADLESS || mode > ASTER_DISPLAY_MODE_LANDSCAPE) {
		return ASTER_EINVAL;
	}
#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_NATIVE)
	/* Idle system UI has one orientation. APP manifests use the platform
     * orientation API through the runtime lease, independently of this. */
	if (mode == ASTER_DISPLAY_MODE_LANDSCAPE)
		return ASTER_ENOTSUP;
#endif
	if (!runtime_inited)
		return ASTER_ESTATE;
	k_mutex_lock(&app_lock, K_FOREVER);
	int result = ASTER_OK;
	if (current || worker_pending)
		result = ASTER_EBUSY;
	else
		atomic_set(&display_mode_request, mode);
	k_mutex_unlock(&app_lock);
	return result;
}

static void apply_display_mode(void)
{
	int mode = (int)atomic_set(&display_mode_request, -1);
	if (mode < 0)
		return;
#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_NATIVE)
	aster_launcher_hide();
#endif
	int err = aster_plat_display_set_enabled(mode != ASTER_DISPLAY_MODE_HEADLESS);
	if (!err && mode != ASTER_DISPLAY_MODE_HEADLESS) {
		err = aster_plat_display_orientation_set(mode == ASTER_DISPLAY_MODE_PORTRAIT
		                                                 ? ASTER_ORIENT_PORTRAIT
		                                                 : ASTER_ORIENT_LANDSCAPE);
#if IS_ENABLED(CONFIG_ASTER_LVGL)
		aster_ui_lvgl_resync_window();
#endif
#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_NATIVE)
		aster_launcher_request_show();
#endif
	}
	if (err)
		LOG_ERR("display mode %d failed: %d", mode, err);
	else
		LOG_INF("display mode: %s", mode == ASTER_DISPLAY_MODE_HEADLESS   ? "headless"
		                            : mode == ASTER_DISPLAY_MODE_PORTRAIT ? "portrait"
		                                                                  : "landscape");
}

static void worker_fn(void *p1, void *p2, void *p3);

/* APP orientation is applied on the UI worker before initialization.
 * With the native launcher enabled, every teardown restores portrait,
 * including startup failure and an APP without a direction declaration.
 * Without a native launcher, retain the previous platform orientation. */
static struct {
	int8_t from; /* what the window was before we changed it */
	int8_t to;   /* what we set; ASTER_ORIENT_ANY = no lease is held */
} orient_lease = {ASTER_ORIENT_ANY, ASTER_ORIENT_ANY};

static void orient_lease_take(const aster_app_rec_t *rec)
{
	const int want = rec->want_orientation;
	const char *name = aster_pkg_orientation_name((int8_t)want);
	int cur, err;

	if (!name) {
		return; /* declared nothing (ASTER_ORIENT_ANY) */
	}
	cur = aster_plat_display_orientation_get();
	if (cur < 0) {
		LOG_DBG("app %s asked for %s; this build has no display", rec->id, name);
		return;
	}
	if (cur == want) {
		/* Already showing it. Taking a lease here would make teardown
		 * write a register to restore a window it never changed. */
		return;
	}
	err = aster_plat_display_orientation_set(want);
	if (err) {
		/* Advisory, not a gate (S5): the package installs and runs on
		 * a board that cannot provide the window -- it just gets the
		 * one the panel shows. Loud, because an app laid out for the
		 * other aspect will look wrong and that is otherwise a
		 * mystery on the glass. */
		LOG_WRN("app %s declared %s, which this panel refused (%d); "
		        "starting on %s",
		        rec->id, name, err, aster_pkg_orientation_name((int8_t)cur));
		return;
	}
	orient_lease.from = (int8_t)cur;
	orient_lease.to = (int8_t)want;
	LOG_INF("app %s: window -> %s (was %s)", rec->id, name,
	        aster_pkg_orientation_name((int8_t)cur));
}

/* Give the window back. Called on BOTH ways out of worker_fn -- an app that
 * failed to start holds the lease too -- and always before worker_done is
 * given, so a stop that immediately starts the next app cannot have its
 * lease cleared by this one's teardown. */
static void orient_lease_release(void)
{
#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_NATIVE)
	const int8_t back_to = ASTER_ORIENT_PORTRAIT;
#else
	const int8_t back_to = orient_lease.from;
	if (orient_lease.to == ASTER_ORIENT_ANY)
		return;
#endif
	orient_lease.to = ASTER_ORIENT_ANY;
	orient_lease.from = ASTER_ORIENT_ANY;
	int cur = aster_plat_display_orientation_get();
	if (cur < 0 || cur == back_to)
		return;

	if (aster_plat_display_orientation_set(back_to)) {
		LOG_ERR("orientation: could not restore the %s window",
		        aster_pkg_orientation_name(back_to));
	} else {
		LOG_INF("orientation: window -> %s", aster_pkg_orientation_name(back_to));
	}
}

int aster_runtime_init(void)
{
	RuntimeInitArgs args = {0};

	if (runtime_inited) {
		return 0;
	}
	k_mutex_init(&app_lock);

	args.mem_alloc_type = Alloc_With_Allocator;
	args.mem_alloc_option.allocator.malloc_func = (void *)wamr_malloc;
	args.mem_alloc_option.allocator.realloc_func = (void *)wamr_realloc;
	args.mem_alloc_option.allocator.free_func = (void *)wamr_free;
	args.n_native_symbols = aster_native_symbol_count();
	args.native_symbols = aster_native_symbols();
	args.native_module_name = "env";

	if (!wasm_runtime_full_init(&args)) {
		LOG_ERR("wasm_runtime_full_init failed");
		return -EIO;
	}
	k_sem_init(&worker_go, 0, 1);
	k_sem_init(&worker_ready, 0, 1);
	k_sem_init(&worker_done, 0, 1);
	k_work_init(&relaunch_work, relaunch_fn);
	int guard = aster_watchdog_init();
	if (guard) {
		return guard;
	}
	k_thread_stack_t *app_stack =
	        aster_dram_alloc(K_KERNEL_STACK_LEN(CONFIG_ASTER_APP_STACK_SIZE));

	if (app_stack == NULL) {
		LOG_ERR("app stack alloc failed");
		return -ENOMEM;
	}
	k_thread_create(&app_thread_obj, app_stack,
	                K_KERNEL_STACK_LEN(CONFIG_ASTER_APP_STACK_SIZE) - K_KERNEL_STACK_RESERVED,
	                worker_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(7), 0, K_NO_WAIT);
	k_thread_name_set(&app_thread_obj, "aster_app");
	runtime_inited = true;

	uint32_t vmaj, vmin, vpat;
	wasm_runtime_get_version(&vmaj, &vmin, &vpat);
	LOG_INF("ASTER runtime ready (ABI %u.%u, guest cap %d KB, WAMR %u.%u.%u)", ASTER_ABI_MAJOR,
	        ASTER_ABI_MINOR, CONFIG_ASTER_WAMR_HEAP_SIZE / 1024, vmaj, vmin, vpat);
	return 0;
}

aster_app_ctx_t *aster_runtime_owner(void *module_inst)
{
	aster_app_ctx_t *ctx = current;
	if (ctx && module_inst && ctx->module_inst == module_inst) {
		return ctx;
	}
	return NULL;
}

/* ---------- image loading ---------- */

static int load_image(const char *path, uint8_t **out, size_t *out_len, uint32_t linear_initial)
{
	struct fs_dirent st;
	int err = fs_stat(path, &st);
	if (err)
		return err;
	struct fs_file_t f;
	fs_file_t_init(&f);
	err = fs_open(&f, path, FS_O_READ);
	if (err)
		return err;

	uint8_t header[64];
	size_t prefix = MIN((size_t)st.size, sizeof(header));
	err = aster_fs_read_safe(&f, header, prefix);
	if (err < 0 || (size_t)err != prefix) {
		fs_close(&f);
		return err < 0 ? err : -EIO;
	}
	size_t allocation = (size_t)st.size;
	/* A large staging image followed by executable text can split the only
     * large PSRAM hole. Reuse a future-linear-sized staging reservation so
     * releasing it leaves room for the instance and display reserve.
     * The canonical format-6 target section fits in this prefix. XIP must
     * keep its backing image and is deliberately excluded. */
	if (prefix == sizeof(header) && linear_initial >= 1024u * 1024u &&
	    (size_t)st.size > linear_initial / 4u &&
	    get_package_type(header, prefix) == Wasm_Module_AoT &&
	    !wasm_runtime_is_xip_file(header, prefix)) {
		size_t staging = (size_t)linear_initial + ASTER_WAMR_RESERVE + 65536u;
		if (staging <= CONFIG_ASTER_WAMR_HEAP_SIZE && staging > allocation)
			allocation = staging;
	}
	uint8_t *b = aster_psram_alloc(allocation);
	if (!b && allocation > (size_t)st.size) {
		allocation = (size_t)st.size;
		b = aster_psram_alloc(allocation);
	}
	if (!b) {
		fs_close(&f);
		return -ENOMEM;
	}
	memcpy(b, header, prefix);
	size_t tail = (size_t)st.size - prefix;
	err = tail ? aster_fs_read_safe(&f, b + prefix, tail) : 0;
	fs_close(&f);
	if (err < 0 || (size_t)err != tail) {
		aster_psram_free(b);
		return err < 0 ? err : -EIO;
	}
	LOG_INF("AOT staging %u bytes for %u-byte image", (unsigned)allocation, (unsigned)st.size);
	*out = b;
	*out_len = (size_t)st.size;
	return 0;
}

static int ctx_load(aster_app_ctx_t *ctx, const aster_app_rec_t *rec)
{
	char dir[192];
	char path[224];
	int selected = aster_storage_app_code_dir(dir, sizeof(dir), rec->id);
	if (selected) {
		return selected;
	}

	if (!rec->has_aot || !IS_ENABLED(CONFIG_ASTER_AOT)) {
		LOG_ERR("AOT required on device: rebuild and reinstall %s with AOT", rec->id);
		return -ENOTSUP;
	}

	snprintf(path, sizeof(path), "%s/app.aot", dir);
	int err = load_image(path, &ctx->img, &ctx->img_size, rec->mem_initial);
	if (err) {
		LOG_ERR("load required AOT %s: %d", path, err);
		return err;
	}
	if (get_package_type(ctx->img, (uint32_t)ctx->img_size) != Wasm_Module_AoT) {
		LOG_ERR("invalid AOT image: %s", path);
		aster_psram_free(ctx->img);
		ctx->img = NULL;
		return -EINVAL;
	}

	char error_buf[160];
	/* Copy retained strings/data into the module so the input AOT image can
	 * be reclaimed before allocating the much larger guest linear memory.
	 * XIP code still points into that image and must retain its backing. */
	LoadArgs load_args = {0};
	load_args.wasm_binary_freeable =
	        !wasm_runtime_is_xip_file(ctx->img, (uint32_t)ctx->img_size);
	ctx->module = wasm_runtime_load_ex(ctx->img, (uint32_t)ctx->img_size, &load_args, error_buf,
	                                   sizeof(error_buf));
	if (!ctx->module) {
		LOG_ERR("AOT load failed: %s", error_buf);
		aster_psram_free(ctx->img);
		ctx->img = NULL;
		return -EINVAL;
	}

	if (load_args.wasm_binary_freeable &&
	    wasm_runtime_is_underlying_binary_freeable(ctx->module)) {
		LOG_INF("AOT input image reclaimed: %u bytes", (unsigned)ctx->img_size);
		aster_psram_free(ctx->img);
		ctx->img = NULL;
	}

	uint32_t stack_size = rec->mem_stack ? rec->mem_stack : 65536;
	uint32_t heap_size = rec->mem_heap ? rec->mem_heap : 262144;
	uint32_t pages = wamr_guest_pages();
	uint32_t budget = pages * 65536u;
	InstantiationArgs iargs = {0};

	if (stack_size > 512 * 1024) {
		stack_size = 512 * 1024;
	}
	if (heap_size > CONFIG_ASTER_WAMR_HEAP_SIZE) {
		heap_size = CONFIG_ASTER_WAMR_HEAP_SIZE;
	}
	/* Host heap lives inside the linear memory this cap bounds. Leave one
	 * page for the module's own initial memory when the hole is tight. */
	if (budget > 65536u && heap_size + 65536u > budget) {
		heap_size = budget - 65536u;
	}
	iargs.default_stack_size = stack_size;
	iargs.host_managed_heap_size = heap_size;
	iargs.max_memory_pages = pages;
	LOG_INF("guest linear cap %u pages (%u KB heap)", pages, heap_size / 1024u);

	ctx->module_inst =
	        wasm_runtime_instantiate_ex(ctx->module, &iargs, error_buf, sizeof(error_buf));
	if (!ctx->module_inst) {
		LOG_ERR("instantiate: %s", error_buf);
		return -ENOMEM;
	}
	ctx->exec_env = wasm_runtime_create_exec_env(ctx->module_inst, stack_size);
	if (!ctx->exec_env) {
		LOG_ERR("create_exec_env failed");
		return -ENOMEM;
	}

	ctx->f_init = wasm_runtime_lookup_function(ctx->module_inst, "aster_app_init");
	ctx->f_event = wasm_runtime_lookup_function(ctx->module_inst, "aster_app_event");
	ctx->f_start = wasm_runtime_lookup_function(ctx->module_inst, "aster_app_start");
	ctx->f_pause = wasm_runtime_lookup_function(ctx->module_inst, "aster_app_pause");
	ctx->f_resume = wasm_runtime_lookup_function(ctx->module_inst, "aster_app_resume");
	ctx->f_stop = wasm_runtime_lookup_function(ctx->module_inst, "aster_app_stop");
	ctx->f_destroy = wasm_runtime_lookup_function(ctx->module_inst, "aster_app_destroy");

	if (!ctx->f_init || !ctx->f_event) {
		LOG_ERR("app missing aster_app_init/aster_app_event exports");
		return -EINVAL;
	}

	ctx->is_aot = true;
	ctx->mem_max = rec->mem_max ? rec->mem_max : 4u * 1024u * 1024u;
	return 0;
}

/* Report committed Guest linear bytes, not an unsupported global pool query. */
static void ctx_note_linear_memory(aster_app_ctx_t *ctx)
{
	uint64_t first = 0, end = 0;
	if (wasm_runtime_get_app_addr_range(ctx->module_inst, 0, &first, &end) && end >= first &&
	    end - first <= UINT32_MAX) {
		aster_app_mgr_note_mem(ctx->id, (uint32_t)(end - first));
	}
}

static int call_fn(aster_app_ctx_t *ctx, void *func, uint32_t argc, uint32_t *ret)
{
	if (!func) {
		return 0;
	}
	uint32_t argv[2] = {0, 0};
	enum aster_callback_phase phase = func == ctx->f_init      ? ASTER_CB_INIT
	                                  : func == ctx->f_start   ? ASTER_CB_START
	                                  : func == ctx->f_stop    ? ASTER_CB_STOP
	                                  : func == ctx->f_destroy ? ASTER_CB_DESTROY
	                                  : func == ctx->f_pause   ? ASTER_CB_PAUSE
	                                                           : ASTER_CB_RESUME;
	aster_watchdog_begin(ctx->id, phase);
	bool ok = wasm_runtime_call_wasm(ctx->exec_env, func, argc, argv);
	int late = aster_watchdog_end();
	if (late) {
		ctx->crashed = ctx->quit = true;
		return ASTER_ETIMEDOUT;
	}
	if (!ok) {
		const char *ex = wasm_runtime_get_exception(ctx->module_inst);
		if (ctx->exit_clean && ex && strstr(ex, "terminated by user")) {
			/* aster_app_exit() -> wasm_runtime_terminate(): expected */
			LOG_DBG("wasm call ended by aster_app_exit: %s", ex ? ex : "?");
		} else {
			LOG_ERR("trap in wasm call: %s", ex ? ex : "?");
			ctx->crashed = ctx->quit = true;
		}
		wasm_runtime_clear_exception(ctx->module_inst);
		return -EIO;
	}
	if (ret) {
		*ret = argv[0];
	}
	return 0;
}

/* ---------- event loop ---------- */

static void deliver_event(aster_app_ctx_t *ctx, const aster_event_t *ev)
{
	void *native = NULL;
	uint32_t offset =
	        (uint32_t)wasm_runtime_module_malloc(ctx->module_inst, sizeof(*ev), &native);
	if (!offset || !native) {
		return; /* app OOM: drop event */
	}
	memcpy(native, ev, sizeof(*ev));

	uint32_t argv[1] = {offset};
	aster_watchdog_begin(ctx->id, ASTER_CB_EVENT);
	bool ok = wasm_runtime_call_wasm(ctx->exec_env, ctx->f_event, 1, argv);
	int late = aster_watchdog_end();
	if (!ok || late) {
		const char *detail = wasm_runtime_get_exception(ctx->module_inst);
		char ex[128];
		snprintf(ex, sizeof(ex), "%s",
		         detail ? detail : (late ? "callback deadline exceeded" : "?"));
		wasm_runtime_clear_exception(ctx->module_inst);
		wasm_runtime_module_free(ctx->module_inst, offset);
		/* aster_app_exit aborts the in-flight call: that is a clean stop */
		if (!ctx->exit_clean) {
			LOG_ERR("ASTER_TRAP %s: %s", ctx->id, ex);
			ctx->crashed = true;
		}
		ctx->quit = true;
		return;
	}
	wasm_runtime_module_free(ctx->module_inst, offset);
}

/* pending lifecycle callbacks to run on the app thread (WAMR calls must
 * stay on the app thread): set by shell, consumed here. */
#define ASTER_CTRL_NONE 0
#define ASTER_CTRL_PAUSE 1
#define ASTER_CTRL_RESUME 2

/* Drain platform key edges into ASTER_EVENT_KEY (edge stream: pressed 1/0). */
static void drain_keys(aster_app_ctx_t *ctx)
{
	aster_key_evt_t kev[ASTER_PLAT_MAX_KEYS];
	int n = aster_plat_input_keys_poll(kev, ASTER_PLAT_MAX_KEYS);
	for (int i = 0; i < n && !ctx->quit; i++) {
#if IS_ENABLED(CONFIG_ASTER_LVGL)
		if (aster_qpanel_exit_is_open())
			continue;
#endif
		/* Global exit key (platform INPUT_KEY_* code, see Kconfig):
		 * intercepted BEFORE delivery. A press cleanly quits the
		 * foreground app; the normal launch policy then relaunches the
		 * system UI. The home UI itself is never force-quit (else the
		 * exit key would strand the shell with a black panel). Both the
		 * press and the matching release are consumed, so the app never
		 * sees a half edge. */
		if (CONFIG_ASTER_EXIT_KEY_CODE && kev[i].code == CONFIG_ASTER_EXIT_KEY_CODE) {
			if (kev[i].pressed && strcmp(ctx->id, CONFIG_ASTER_SYSTEM_UI) != 0) {
				LOG_INF("exit key: force-quitting %s", ctx->id);
				ctx->exit_clean = true;
				ctx->quit = true;
			}
			continue;
		}
		aster_event_t ev = {0};
		ev.size = sizeof(ev);
		ev.version = 1;
		ev.type = ASTER_EVENT_KEY;
		ev.timestamp_ms = (uint64_t)k_uptime_get();
		ev.u.key.code = kev[i].code;
		ev.u.key.pressed = kev[i].pressed;
		deliver_event(ctx, &ev);
	}
}

/* The quick panel owns the glass while open. Reuse the existing APP
 * pause/resume hooks so older ABI 4.0 packages can clear captured controls
 * without inventing a new touch action or changing the event layout. A
 * manually paused APP remains paused when the overlay closes. */
static int sync_lifecycle_pause(aster_app_ctx_t *ctx)
{
	bool overlay = false;
#if IS_ENABLED(CONFIG_ASTER_LVGL)
	overlay = aster_qpanel_is_open() || aster_qpanel_exit_is_open();
#endif
	bool wanted = ctx->paused || overlay;
	if (wanted == ctx->lifecycle_paused)
		return 0;
	if (wanted) {
		aster_native_frame_abort(ctx);
		int err = call_fn(ctx, ctx->f_pause, 0, NULL);
		if (err)
			return err;
		ctx->lifecycle_paused = true;
		ctx->touch_slots_down = 0;
	} else {
		int err = call_fn(ctx, ctx->f_resume, 0, NULL);
		if (err)
			return err;
		ctx->lifecycle_paused = false;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	aster_plat_audio_effect_suspend(wanted);
#endif
	return 0;
}

#if IS_ENABLED(CONFIG_ASTER_LVGL)
static struct aster_touch_ui_state runtime_touch_ui;
static uint32_t runtime_touch_ui_x, runtime_touch_ui_y;
#endif

static void deliver_touch_event(aster_app_ctx_t *ctx, const aster_event_t *ev)
{
	deliver_event(ctx, ev);
#if IS_ENABLED(CONFIG_ASTER_AXS15231B_RAW_DIAG)
	if (ev->u.touch.action == ASTER_TOUCH_DOWN || ev->u.touch.action == ASTER_TOUCH_UP) {
		LOG_INF("touch delivered app=%s slot=%u action=%u x=%u y=%u quit=%u", ctx->id,
		        ev->u.touch.slot, ev->u.touch.action, ev->u.touch.x, ev->u.touch.y,
		        (unsigned)ctx->quit);
	}
#endif
	if (ctx->quit || ev->u.touch.slot >= ASTER_TOUCH_MAX)
		return;
	uint8_t bit = (uint8_t)(1u << ev->u.touch.slot);
	if (ev->u.touch.action == ASTER_TOUCH_DOWN)
		ctx->touch_slots_down |= bit;
	else if (ev->u.touch.action == ASTER_TOUCH_UP)
		ctx->touch_slots_down &= (uint8_t)~bit;
}

/* The UI service for the app context: the gesture recognizer, the
 * quick-settings sheet, and the two things LVGL needs to stay alive while a
 * guest owns the screen (the indev samples and the timer pump).
 *
 * IT RUNS ABOVE THE `paused` CHECK, and that is the whole reason it is a
 * function. The paused branch is `k_msleep(20); continue;` -- it skips the
 * entire input path, so anything living below it stops existing the moment
 * an app is paused. The touch poll used to live there, which was fine while
 * nothing but the guest cared; now the sheet and the exit gesture depend on
 * it, and a parked app would look like "the panel is broken" and "pull-up
 * does nothing". Only the two DELIVERY points are still gated on `paused`,
 * because those are the ones that call back into wasm.
 *
 * Thread: the same one that runs aster_launcher_pump_idle() (one worker
 * thread, two phases -- the launcher only pumps while no app owns it), so
 * all of this stays single-threaded.
 *
 * Both call sites (frame step 0 and the pacing slice) go through here, not
 * through a second copy of the body: the touch ring is destructive, so two
 * spellings of "poll it" are two consumers stealing samples from each
 * other. */
static void ui_service(aster_app_ctx_t *ctx)
{
#if IS_ENABLED(CONFIG_ASTER_LVGL)
	/* The previous LVGL pump may have closed the overlay. Pair that pause
	 * before the next queued DOWN reaches wasm, whose resume hook may clear
	 * captured controls. */
	if (sync_lifecycle_pause(ctx) != 0 || ctx->quit)
		return;
	aster_touch_evt_t tev[ASTER_PLAT_TOUCH_EVENT_QUEUE];
	int n = aster_plat_input_poll(tev, ARRAY_SIZE(tev));
	uint32_t masks[ASTER_PLAT_TOUCH_EVENT_QUEUE];
	for (int i = 0; i < n; ++i)
		masks[i] = tev[i].contact_mask;
	aster_touch_ui_begin_batch(&runtime_touch_ui, masks, (uint8_t)n);

	for (int i = 0; i < n && !ctx->quit; i++) {
		if (aster_launcher_power_touch(tev[i].contact_mask != 0))
			continue;
		bool pressed = tev[i].action != ASTER_TOUCH_UP;
		struct aster_touch_ui_decision ui =
		        aster_touch_ui_accept(&runtime_touch_ui, (uint8_t)i, tev[i].action,
		                              tev[i].slot, tev[i].contact_mask);
		if (ui.reset_gesture) {
			aster_gesture_reset();
		}
		if (ui.release_pointer) {
			lv_indev_wait_release(aster_ui_lvgl_indev());
			aster_ui_lvgl_pointer(runtime_touch_ui_x, runtime_touch_ui_y, false);
		}
		if (ui.route) {
			runtime_touch_ui_x = tev[i].x;
			runtime_touch_ui_y = tev[i].y;
			/* Asked per sample because an earlier event in this batch may
			 * have opened or closed the quick-settings sheet. Touch input
			 * is already in the current display's logical orientation. */
			aster_gest_t g = aster_gesture_feed(tev[i].x, tev[i].y, pressed,
			                                    aster_qpanel_allow(false),
			                                    (int32_t)aster_ui_lvgl_height());
			aster_ui_lvgl_pointer(tev[i].x, tev[i].y, pressed);
			if (g != ASTER_GEST_NONE) {
				lv_indev_wait_release(aster_ui_lvgl_indev());
				if (aster_qpanel_on_gesture(g, ASTER_QPANEL_OVER_APP)) {
					LOG_INF("runtime: pull-down (%d,%d) -> panel %s",
					        (int)tev[i].x, (int)tev[i].y,
					        aster_qpanel_is_open() ? "open" : "closed");
					ctx->touch_suppressed = true;
					continue;
				}
				if (g == ASTER_GEST_PANEL_UP) {
					bool opened = aster_qpanel_request_exit(ctx->rec->name);
					aster_gesture_reset();
					LOG_INF("runtime: pull-up -> return confirmation %s (%s)",
					        ctx->id, opened ? "open" : "unavailable");
					ctx->touch_suppressed = true;
					continue;
				}
			}
		}

		/* The overlay takes input ownership. Its pause hook clears any
		 * captured app controls; physical events remain suppressed until all
		 * contacts lift, so a held finger cannot leak into the resumed app. */
		bool overlay = aster_qpanel_is_open() || aster_qpanel_exit_is_open();
		if (ctx->paused || overlay) {
			ctx->touch_suppressed = true;
			if (sync_lifecycle_pause(ctx) != 0 || ctx->quit)
				return;
		}
		if (ctx->touch_suppressed) {
			if (tev[i].contact_mask == 0)
				ctx->touch_suppressed = false;
			continue;
		}
		aster_event_t ev = {0};
		ev.size = sizeof(ev);
		ev.version = 1;
		ev.type = ASTER_EVENT_TOUCH;
		ev.timestamp_ms = (uint64_t)k_uptime_get();
		ev.u.touch.x = tev[i].x;
		ev.u.touch.y = tev[i].y;
		ev.u.touch.action = tev[i].action;
		ev.u.touch.slot = tev[i].slot;
		(void)aster_plat_display_app_touch(&ev.u.touch.x, &ev.u.touch.y);
		deliver_touch_event(ctx, &ev);
	}

	/* Keys go straight into wasm, so they keep the old gate: an app that
	 * asked to be paused should not have its entry functions called behind
	 * its back. The exit key is the one casualty, and it was already
	 * unreachable on a paused app before this refactor. */
	if (!ctx->paused && !aster_qpanel_is_open() && !aster_qpanel_exit_is_open()) {
		drain_keys(ctx);
	}

	/* The sheet is firmware LVGL, but nothing else advances the cpfont
	 * pipeline while an app owns the worker: aster_ui_fonts_poll() lives in
	 * aster_launcher_pump_idle(), and worker_fn() runs app_event_loop()
	 * *instead* of that. So a miss-queued glyph stayed in staging forever
	 * and the sheet drew blank CJK -- same string, some codepoints present
	 * (cached from the launcher) and some not. App-side spelling only:
	 * acking here would eat the guest's own ABI 3.1 repaint request. */
	if (aster_ui_fonts_advance()) {
		lv_obj_t *scr = aster_ui_lvgl_screen();

		if (scr) {
			lv_obj_invalidate(scr);
		}
	}

	/* The launcher normally polls the sheet. While a guest owns this
	 * worker, service radio completion and status from this same UI thread. */
	aster_qpanel_tick();
	if (sync_lifecycle_pause(ctx) != 0 || ctx->quit)
		return;

	/* Keeps the LVGL timer alive while an app owns the worker: it services
	 * the screenshot poll (the shell blocks on it) and drains async flush
	 * waits. The screen tree holds the sheet and nothing else, so no
	 * launcher pixels leak from this pump. */
	aster_native_frame_refresh(ctx);
	aster_ui_lvgl_pump();
	if (aster_qpanel_take_exit_confirmed()) {
		ctx->exit_clean = true;
		ctx->quit = true;
		LOG_INF("runtime: confirmed return -> %s", ctx->id);
	}
#else
	/* Headless: no gestures, no sheet, no LVGL -- just the guest's own
	 * input, and therefore nothing worth doing while it is parked. The
	 * early return reproduces the old placement below the paused check,
	 * which the LVGL build deliberately does not. */
	if (ctx->paused) {
		return;
	}
	aster_touch_evt_t tev[ASTER_PLAT_TOUCH_EVENT_QUEUE];
	int n = aster_plat_input_poll(tev, ARRAY_SIZE(tev));

	for (int i = 0; i < n && !ctx->quit; i++) {
		aster_event_t ev = {0};
		ev.size = sizeof(ev);
		ev.version = 1;
		ev.type = ASTER_EVENT_TOUCH;
		ev.timestamp_ms = (uint64_t)k_uptime_get();
		ev.u.touch.x = tev[i].x;
		ev.u.touch.y = tev[i].y;
		ev.u.touch.action = tev[i].action;
		ev.u.touch.slot = tev[i].slot;
		/* Same app-space mapping as the LVGL branch above; here there is
		 * no firmware UI to keep apart from it. */
		(void)aster_plat_display_app_touch(&ev.u.touch.x, &ev.u.touch.y);
		if (ctx->touch_suppressed) {
			if (tev[i].contact_mask == 0)
				ctx->touch_suppressed = false;
			continue;
		}
		deliver_touch_event(ctx, &ev);
	}
	drain_keys(ctx);
#endif
}

/* N5.5: deliver at most one pending network state change before the frame
 * event. Only handles owned by this APP session are eligible (the ring is
 * keyed by owner), so a neighbour APP or the CLI can never be observed. */
uint32_t aster_net_public_handle(uint64_t owner, uint32_t kind, uint32_t internal);

static void pump_net_events(aster_app_ctx_t *ctx)
{
#if IS_ENABLED(CONFIG_ASTER_NET)
	if (!ctx->network_owner)
		return;
	uint32_t handle = 0, kind = 0, state = 0;
	if (!aster_network_event_take(ctx->network_owner, &handle, &kind, &state))
		return;
	uint32_t pub = aster_net_public_handle(ctx->network_owner, kind, handle);
	if (!pub)
		return;
	aster_event_t ev = {0};
	ev.size = sizeof(ev);
	ev.version = 1;
	ev.type = ASTER_EVENT_SYS;
	ev.timestamp_ms = (uint64_t)k_uptime_get();
	ev.u.sys.code = ASTER_SYS_NET_STATE;
	ev.u.sys.value = pub;
	ev.u.data[2] = kind;
	ev.u.data[3] = state;
	deliver_event(ctx, &ev);
#endif
}

static void app_event_loop(aster_app_ctx_t *ctx)
{
#if IS_ENABLED(CONFIG_ASTER_LVGL)
	aster_touch_ui_reset(&runtime_touch_ui);
	runtime_touch_ui_x = runtime_touch_ui_y = 0;
#endif
	/* ctx->start_ms is set by the caller, before aster_app_init -- see the
	 * comment there. It is NOT set here: by the time this loop runs the app
	 * has already been given control and may already have taken a baseline. */
	uint32_t frame_period = ctx->framerate ? (1000 / ctx->framerate) : 33;

	while (!ctx->quit) {
		if (aster_power_pending()) {
			ctx->quit = true;
			break;
		}
		uint64_t loop_start = (uint64_t)k_uptime_get();

		/* lifecycle callbacks (pause/resume) run here, not on shell thread */
		switch (ctx->pending_ctrl) {
		case ASTER_CTRL_PAUSE:
			ctx->paused = true;
			if (ctx->touch_slots_down)
				ctx->touch_suppressed = true;
			ctx->pending_ctrl = ASTER_CTRL_NONE;
			if (sync_lifecycle_pause(ctx) != 0)
				continue;
			continue;
		case ASTER_CTRL_RESUME:
			ctx->paused = false;
			ctx->pending_ctrl = ASTER_CTRL_NONE;
			if (sync_lifecycle_pause(ctx) != 0)
				continue;
			break;
		default:
			break;
		}

		/* 0) input + gestures + the sheet. ABOVE the paused check on
		 * purpose -- see ui_service(). Below it, a paused app would
		 * also have a dead panel, a dead pull-up, and an LVGL timer
		 * that stops draining the shell's screenshot poll. */
		ui_service(ctx);

		if (ctx->paused
#if IS_ENABLED(CONFIG_ASTER_LVGL)
		    || aster_qpanel_exit_is_open()
#endif
		) {
			k_msleep(20);
			continue;
		}

		/* 2) timers */
		for (int i = 0; i < ASTER_TIMER_MAX && !ctx->quit; i++) {
			aster_timer_t *t = &ctx->timers[i];
			if (t->used && t->next_ms && (uint64_t)k_uptime_get() >= t->next_ms) {
				aster_event_t ev = {0};
				ev.size = sizeof(ev);
				ev.version = 1;
				ev.type = ASTER_EVENT_TIMER;
				ev.timestamp_ms = (uint64_t)k_uptime_get();
				ev.u.timer.id = ASTER_HTYPE_TIMER | (uint32_t)(i + 1);
				ev.u.timer.user = t->user;
				deliver_event(ctx, &ev);
				if (t->repeat) {
					t->next_ms = (uint64_t)k_uptime_get() + t->period_ms;
				} else {
					t->used = false;
				}
			}
		}

		/* 2b) N5.5 network state change (coalesced, one per frame) */
		if (!ctx->quit)
			pump_net_events(ctx);

		/* 3) frame */
		if (!ctx->quit) {
			aster_event_t ev = {0};
			ev.size = sizeof(ev);
			ev.version = 1;
			ev.type = ASTER_EVENT_FRAME;
			ev.timestamp_ms = (uint64_t)k_uptime_get();
			ev.u.frame.frame = ctx->frame_no++;
			deliver_event(ctx, &ev);
		}

		ctx_note_linear_memory(ctx);

		/* Pace to the framerate, but slice the sleep so touch latency
		 * stays low: a single k_msleep(frame) would make the runtime
		 * sample input only every ~33 ms and drop move points that the
		 * (faster) driver poll reports in between — finger strokes
		 * arrive as sparse DOWN/UP pairs and paint draws nothing.
		 * Drain input every ~5 ms within the remaining frame budget. */
		uint64_t spent = (uint64_t)k_uptime_get() - loop_start;
		uint32_t period = ctx->framerate ? (1000 / ctx->framerate) : frame_period;
		int64_t remain = (int64_t)period - (int64_t)spent;

		/* Floor the sleep at one tick even when the frame overran its
		 * budget. This is a single-core part (CONFIG_MP_MAX_NUM_CPUS=1)
		 * and the worker runs preemptively, so a render that takes
		 * longer than the period would otherwise drive the loop with
		 * no yield at all: every thread at a lower priority -- the
		 * shell above all -- stops getting scheduled and the device
		 * looks wedged until the app exits (no `aster app stop`, no SD
		 * access). 1 ms is ~4% of a 26 ms frame and buys back a
		 * responsive system. */
		if (remain <= 0) {
			remain = 1;
		}
		while (remain > 0 && !ctx->quit) {
			int64_t slice = remain < 5 ? remain : 5;
			k_sleep(K_MSEC((int32_t)slice));
			remain -= slice;

			/* The SAME service, not a second copy of its body: this
			 * slice is the low-latency half of the loop and it has to
			 * see exactly the same input path as step 0. Two spellings
			 * of "poll the touch ring" is two places for the recognizer
			 * to be fed from -- and the ring is destructive, so a
			 * second consumer would silently steal samples from the
			 * first. */
			ui_service(ctx);
		}
		if (remain <= 0 && spent == 0) {
			k_yield();
		}
	}
}

static void ctx_cleanup(aster_app_ctx_t *ctx)
{
	if (!ctx) {
		return;
	}
#if IS_ENABLED(CONFIG_ASTER_LVGL)
	aster_gfx_drop_all(); /* free sprite-cache slots held by this app */
#endif
	if (ctx->module_inst) {
		aster_device_raster_release();
	}
	aster_native_frame_release(ctx);
	aster_native_release_network(ctx);
	aster_native_release_audio_stream(ctx);
	aster_native_release_files(ctx);

	if (ctx->exec_env) {
		wasm_runtime_destroy_exec_env(ctx->exec_env);
		ctx->exec_env = NULL;
	}
	if (ctx->module_inst) {
		wasm_runtime_deinstantiate(ctx->module_inst);
		ctx->module_inst = NULL;
	}
	if (ctx->module) {
		wasm_runtime_unload(ctx->module);
		ctx->module = NULL;
	}
	if (ctx->img) {
		aster_psram_free(ctx->img);
		ctx->img = NULL;
	}
}

/* Load + init + start the pending app. Runs on the worker thread (all WAMR
 * calls are bound to it). Returns ASTER_OK once the app is ready to run its
 * event loop; on failure everything allocated so far is reclaimed. */
static int ctx_startup(aster_app_ctx_t *ctx)
{
	/* A package can remain installed when the display mode changes. Recheck
     * its requirements on the worker after applying a queued mode change. */
	aster_app_rec_t *rec = ctx->rec;
	int err = aster_app_mgr_check_launch(rec);
	if (err)
		return err;
	err = ctx_load(ctx, rec);
	if (err) {
		/* ctx_load returns with img/module/inst partially acquired on
		 * every failure path; without this the PSRAM pool bleeds a few
		 * hundred KB per failed start (observed: transient exec_env
		 * failure -> 15x start/stop cascade -> pool exhausted). */
		ctx_cleanup(ctx);
		return ASTER_ECORRUPT;
	}

	/* The app's clock starts when the app does -- here, not in
	 * app_event_loop(). aster_time_now_ms() is specified as "ms since this app
	 * started" (abi-v1.md), and an app's natural place to take a baseline is
	 * aster_app_init. With start_ms still 0 during init, that first call
	 * returned the DEVICE uptime instead; the baseline was then ~700000 ms
	 * while every later call was app-relative, so the first delta computed
	 * against it wrapped to ~4.29e9. Observed on gfxshow: `fps=0
	 * t=4294259866` on the first report of every run, every later report
	 * correct -- no error, no clamp, just one absurd interval at the top. */
	ctx->start_ms = (uint64_t)k_uptime_get();

	uint32_t init_ret = 0;
	int init_call = call_fn(ctx, ctx->f_init, 0, &init_ret);
	if (init_call != 0) {
		if (!ctx->exit_clean) {
			LOG_ERR("aster_app_init failed: %d", init_call);
			ctx_cleanup(ctx);
			return init_call == ASTER_ETIMEDOUT ? ASTER_ETIMEDOUT : ASTER_ECORRUPT;
		}
		ctx->quit = true; /* exited from within init: skip straight to teardown */
		return ASTER_OK;
	}
	if (init_ret != 0) {
		LOG_ERR("aster_app_init refused (%d)", (int)init_ret);
		ctx_cleanup(ctx);
		return ASTER_ESTATE;
	}

	int start_call = call_fn(ctx, ctx->f_start, 0, NULL);
	if (start_call != 0 && !ctx->exit_clean) {
		ctx_cleanup(ctx);
		return start_call == ASTER_ETIMEDOUT ? ASTER_ETIMEDOUT : ASTER_ECORRUPT;
	}
	if (ctx->exit_clean) {
		ctx->quit = true;
	}
	return ASTER_OK;
}

static void worker_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		aster_power_poll();
		apply_display_mode();
#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_FLUX)
		uint32_t idle_wait = aster_launcher_idle_wait_ms();
#else
		uint32_t idle_wait = 10;
#endif
		if (k_sem_take(&worker_go, K_MSEC(idle_wait))) {
#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_NATIVE)
			if (aster_deploy_ui_tick())
				continue;
			aster_launcher_pump_idle();
#endif
			continue;
		}
#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_NATIVE)
		aster_deploy_snapshot deployment;
		if (aster_deploy_get(&deployment))
			aster_deploy_dismiss(deployment.generation);
		aster_deploy_ui_close();
		aster_launcher_hide();
#endif
		aster_app_ctx_t *ctx = worker_pending;
		/* Keep the pending reservation until startup has finished. Async
		 * callers release app_lock before we run, so clearing it before
		 * publishing current would allow a second launch during orientation
		 * setup and overwrite the startup completion state. */

		/* The launcher is down and this is the thread that owns LVGL:
		 * the one moment the window can be turned without tearing a
		 * frame that is mid-flush. Before ctx_startup, so the app's
		 * aster_app_init sees the space it asked for. */
		orient_lease_take(ctx->rec);

		/* publish the owner *before* running aster_app_init: native
		 * calls (surface/fs) resolve ctx_of() during init too */
#if IS_ENABLED(CONFIG_ASTER_LVGL)
		aster_ui_lvgl_resync_window();
		aster_gesture_reset();
		aster_font_sd_session_begin();
		aster_ui_fonts_prepare(aster_ui_lvgl_width(), aster_ui_lvgl_height(),
		                       ctx->rec->name);
#endif
		current = ctx;
		worker_result = ctx_startup(ctx);
		if (worker_result != ASTER_OK) {
#if IS_ENABLED(CONFIG_ASTER_LVGL)
			aster_font_sd_session_end();
#endif
			current = NULL;
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
			(void)aster_plat_audio_stop();
			aster_plat_audio_effect_reset();
#endif
			/* the ctx never ran: hand the record back, aster_app_start
			 * published it as RUNNING before the handoff */
			aster_app_mgr_set_state(ctx->id, ASTER_APP_STATE_CRASHED,
			                        (uint32_t)-worker_result);
			/* this path skips the teardown below, and it is the
			 * launcher -- not another app -- that comes back, so
			 * the window has to be put back here too. */
			orient_lease_release();
			LOG_WRN("app startup failed: %s (%d)", ctx->id, worker_result);
			k_free(ctx);
			if (atomic_cas(&worker_sync_start, 1, 0)) {
				k_sem_give(&worker_ready);
			}
			worker_pending = NULL;
			continue;
		}

		if (!ctx->quit) {
			ctx->state = ASTER_APP_STATE_RUNNING;
			aster_app_mgr_set_state(ctx->id, ASTER_APP_STATE_RUNNING, 0);
			aster_app_mgr_note_start(ctx->id, (uint64_t)k_uptime_get());
			LOG_INF("app started: %s (%s, %u KB, %s)", ctx->id, ctx->rec->name,
			        (unsigned)(ctx->img_size / 1024), ctx->is_aot ? "AOT" : "wasm");
		}
		if (atomic_cas(&worker_sync_start, 1, 0)) {
			k_sem_give(&worker_ready);
		}
		worker_pending = NULL;

		app_event_loop(ctx);

		/* teardown (wasm calls must run on this thread) */
		call_fn(ctx, ctx->f_stop, 0, NULL);
		call_fn(ctx, ctx->f_destroy, 0, NULL);
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
		/* Reclaim native effect buffers even if a guest callback trapped. */
		(void)aster_plat_audio_stop();
		aster_plat_audio_effect_reset();
#endif

		char id[64];
		strncpy(id, ctx->id, sizeof(id) - 1);
		id[sizeof(id) - 1] = 0;
		bool crashed = ctx->crashed;
#if IS_ENABLED(CONFIG_ASTER_LVGL)
		aster_font_sd_session_end();
#endif
		ctx_cleanup(ctx);
		k_free(ctx);

#if IS_ENABLED(CONFIG_ASTER_LVGL)
		/* The app under the sheet is gone -- stopped, crashed, or pulled
		 * up -- and the sheet has to go WITH it, non-restoring: its saved
		 * frame is this app's last picture, and painting that over the
		 * launcher that is about to replace it would be a ghost. Also
		 * clears the freeze flag; left armed, the next app would start
		 * with every present already swallowed (a black screen with no
		 * obvious cause). Here rather than in the loop above because the
		 * `continue`s there skip this -- and before relaunch_policy_after
		 * so the launcher is not raised with a stale sheet on top of it. */
		aster_qpanel_on_app_stop();
#endif

		aster_app_mgr_set_state(id,
		                        crashed ? ASTER_APP_STATE_CRASHED : ASTER_APP_STATE_STOPPED,
		                        crashed ? (uint32_t)-ASTER_ECORRUPT : 0);
		if (crashed) {
			LOG_ERR("app crashed: %s (resources reclaimed)", id);
		}

		/* Put the window back before anything is drawn on it again --
		 * the launcher below only has a portrait layout. Before the give: a shell `aster app stop`
		 * returns on worker_done and can start the next app's lease
		 * immediately. */
		orient_lease_release();

		current = NULL;
		k_sem_give(&worker_done);
		bool installed;
#if IS_ENABLED(CONFIG_ASTER_LVGL)
		installed = aster_app_mgr_finish_install_progress(id, !crashed,
		                                                  aster_ui_install_progress, NULL);
		aster_ui_install_end();
#else
		installed = aster_app_mgr_finish_install(id, !crashed);
#endif
		if (installed) {
			if (!crashed && aster_runtime_launch_async(id) == ASTER_OK)
				continue;
		}

		/* ABI 1.2 launch policy: handoff target or home UI, deferred
		 * to sysworkq (worker cannot launch itself). After the give so
		 * a pending aster_app_stop returns first and its sem-reset in
		 * aster_app_start cannot race our teardown. */
		relaunch_policy_after(id);
	}
}

static int app_start_common(const char *id, bool wait_ready)
{
	if (aster_power_pending())
		return ASTER_EBUSY;
	if (!id || !id[0]) {
		return ASTER_EINVAL;
	}
	if (!runtime_inited) {
		return ASTER_ESTATE;
	}
	if (!aster_storage_mounted()) {
		return ASTER_EIO;
	}

	k_mutex_lock(&app_lock, K_FOREVER);
	aster_app_mgr_files_lock();
	bool files_locked = true;
	int ret = ASTER_OK;

	if (current || worker_pending) {
		ret = ASTER_EBUSY; /* V1: one app at a time */
		goto out;
	}
	const aster_app_rec_t *rec = aster_app_mgr_find(id);
	if (!rec) {
		ret = ASTER_ENOENT;
		goto out;
	}
	if (rec->state == ASTER_APP_STATE_RUNNING || rec->state == ASTER_APP_STATE_PAUSED) {
		ret = ASTER_EBUSY;
		goto out;
	}
	if (rec->abi_major != ASTER_ABI_MAJOR) {
		LOG_ERR("abi mismatch: 需用新 SDK 重编 (device %u app %u)",
		        (unsigned)ASTER_ABI_MAJOR, rec->abi_major);
		ret = ASTER_EABI;
		goto out;
	}

	ret = aster_app_mgr_check_launch(rec);
	if (ret)
		goto out;

	aster_app_ctx_t *ctx = k_calloc(1, sizeof(*ctx));
	if (!ctx) {
		ret = ASTER_ENOMEM;
		goto out;
	}
	strncpy(ctx->id, id, sizeof(ctx->id) - 1);
	ctx->framerate = 30;
	/* find() hands back a const view because the record is app_mgr's, but
	 * the runtime keeps a writable handle: ctx_load downgrades has_aot when
	 * a corrupt AOT image forces the wasm fallback (see ctx_load, and
	 * aster_app_mgr.c's own has_aot writes). Cast documents that intent. */
	ctx->rec = (aster_app_rec_t *)rec;

	/* Publish the record as RUNNING *before* the handoff: from here the
	 * worker owns the ctx -- and reads ctx->rec -- while it loads the
	 * image, so a record left at STOPPED would let a concurrent
	 * `aster app uninstall` delete the app directory mid-load and compact
	 * recs[] under ctx->rec. The manager keys its uninstall guard and its
	 * rescan preservation off this state, so it must cover the whole ctx
	 * lifetime: worker_fn's startup-failure path hands it back to STOPPED
	 * and teardown sets CRASHED/STOPPED once the ctx is gone. */
	aster_app_mgr_set_state(id, ASTER_APP_STATE_RUNNING, 0);
	/* The live-state reservation now rejects upgrades. Release before the
	 * worker calls guest init, which may itself call appmgr APIs. */
	aster_app_mgr_files_unlock();
	files_locked = false;

	/* hand the whole launch to the worker: load -> init -> start.
	 * `current` is set there before wasm executes, so aster_app_exit and
	 * owner lookups work even inside aster_app_init. */
	k_sem_reset(&worker_done); /* drop counts from a prior self-exit */
	k_sem_reset(&worker_ready);
	atomic_set(&worker_sync_start, wait_ready ? 1 : 0);
	worker_pending = ctx;
	k_sem_give(&worker_go);
	if (!wait_ready) {
		ret = ASTER_OK;
		goto out;
	}
	if (k_sem_take(&worker_ready, K_MSEC(15000))) {
		atomic_set(&worker_sync_start, 0);
		LOG_ERR("worker wedged launching %s", id);
		ret = ASTER_ETIMEDOUT;
		goto out;
	}
	ret = worker_result;
out:
	if (files_locked) {
		aster_app_mgr_files_unlock();
	}
	k_mutex_unlock(&app_lock);
	return ret;
}

int aster_app_start(const char *id)
{
	return app_start_common(id, true);
}

int aster_app_stop(const char *id)
{
	k_mutex_lock(&app_lock, K_FOREVER);
	aster_app_ctx_t *ctx = current;
	int ret = ASTER_OK;

	if (!ctx || strcmp(ctx->id, id) != 0) {
		ret = ASTER_ENOENT;
		goto out;
	}
	ctx->quit = true;
	ctx->paused = false;
	ctx->pending_ctrl = ASTER_CTRL_NONE;
	if (k_sem_take(&worker_done, K_MSEC(5000))) {
		/* worker stuck inside wasm: app stays marked; resources leak
		 * until reboot but the shell remains usable */
		LOG_ERR("app %s did not stop in time", id);
		ret = ASTER_ETIMEDOUT;
		goto out;
	}
	LOG_INF("app stopped: %s", id);
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	(void)aster_plat_audio_stop();
#endif
out:
	k_mutex_unlock(&app_lock);
	return ret;
}

int aster_app_pause(const char *id)
{
	k_mutex_lock(&app_lock, K_FOREVER);
	aster_app_ctx_t *ctx = current;
	int ret = ASTER_OK;
	/* id not the running app -> ENOENT (same as stop); id matches but it
	 * is not RUNNING -> ESTATE (e.g. double pause). */
	if (!ctx || strcmp(ctx->id, id) != 0) {
		ret = ASTER_ENOENT;
		goto out;
	}
	if (ctx->state != ASTER_APP_STATE_RUNNING) {
		ret = ASTER_ESTATE;
		goto out;
	}
	ctx->pending_ctrl = ASTER_CTRL_PAUSE; /* consumed on app thread */
	ctx->state = ASTER_APP_STATE_PAUSED;
	aster_app_mgr_set_state(id, ASTER_APP_STATE_PAUSED, 0);
	LOG_INF("app paused: %s", id);
out:
	k_mutex_unlock(&app_lock);
	return ret;
}

int aster_app_resume(const char *id)
{
	k_mutex_lock(&app_lock, K_FOREVER);
	aster_app_ctx_t *ctx = current;
	int ret = ASTER_OK;
	if (!ctx || strcmp(ctx->id, id) != 0) {
		ret = ASTER_ENOENT;
		goto out;
	}
	if (ctx->state != ASTER_APP_STATE_PAUSED) {
		ret = ASTER_ESTATE;
		goto out;
	}
	ctx->pending_ctrl = ASTER_CTRL_RESUME; /* consumed on app thread */
	ctx->state = ASTER_APP_STATE_RUNNING;
	aster_app_mgr_set_state(id, ASTER_APP_STATE_RUNNING, 0);
	LOG_INF("app resumed: %s", id);
out:
	k_mutex_unlock(&app_lock);
	return ret;
}

aster_app_ctx_t *aster_app_current(void)
{
	return current;
}

/* ---------- system-UI launch policy (ABI 1.2) ----------
 * Two relaunch paths run after an app fully tears down (worker thread):
 *  - handoff: the exiting app was itself the launcher and called
 *    aster_appmgr_start(target) -> launch target immediately;
 *  - home: any other app exits (clean, self-stop or crash) and the board
 *    configures a system UI -> re-launch CONFIG_ASTER_SYSTEM_UI so the device
 *    is never UI-less after boot. The UI itself exiting is final (no loop).
 * The policy handler runs on the system workqueue and enqueues the next
 * app without waiting for the worker to initialize it. */

static void relaunch_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	char id[64];

	/* Copy the target under app_lock, then release it before enqueueing. */
	k_mutex_lock(&app_lock, K_FOREVER);
	strncpy(id, relaunch_id, sizeof(id));
	relaunch_id[0] = 0;
	k_mutex_unlock(&app_lock);

	if (!id[0]) {
		return;
	}
	/* App initialization runs on the UI worker and can need system workqueue
	 * services (notably audio/storage). The policy handler must only enqueue;
	 * waiting synchronously here would occupy sysworkq during that init. */
	int ret = aster_runtime_launch_async(id);
	if (ret != ASTER_OK) {
		LOG_WRN("policy launch %s: %d", id, ret);
	}
}

int aster_runtime_handoff(const char *id)
{
	if (!current) {
		return ASTER_ESTATE;
	}
	if (!strcmp(current->id, id)) {
		return ASTER_EINVAL;
	}
	if (!aster_app_mgr_find(id)) {
		return ASTER_ENOENT;
	}
	k_mutex_lock(&app_lock, K_FOREVER);
	strncpy(relaunch_id, id, sizeof(relaunch_id) - 1);
	relaunch_id[sizeof(relaunch_id) - 1] = 0;
	current->quit = true;
	k_mutex_unlock(&app_lock);
	return ASTER_OK;
}

/* Built-in launcher card tap (worker thread, no running app): enqueue `id`
 * for startup after this callback returns, without waiting on the worker. */
int aster_runtime_launch_async(const char *id)
{
	/* The launcher callback runs on worker_fn itself. Queue the ctx and return;
	 * worker_fn consumes it on its next loop pass after LVGL dispatch finishes.
	 * This also leaves sysworkq free while the app initializes. */
	return app_start_common(id, false);
}

void aster_runtime_boot_ui(void)
{
	if (!runtime_inited) {
		return;
	}
#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_NATIVE)
	/* Built-in launcher: the worker thread owns LVGL, so only flag the
	 * request; its idle pump draws home on the next pass (< 10 ms). */
	aster_launcher_request_show();
	LOG_INF("system ui: built-in launcher");
	return;
#else
	if (sizeof(CONFIG_ASTER_SYSTEM_UI) <= 1) {
		return;
	}
	if (!aster_app_mgr_find(CONFIG_ASTER_SYSTEM_UI)) {
		LOG_WRN("system ui %s not installed; shell only", CONFIG_ASTER_SYSTEM_UI);
		return;
	}
	k_mutex_lock(&app_lock, K_FOREVER);
	strncpy(relaunch_id, CONFIG_ASTER_SYSTEM_UI, sizeof(relaunch_id) - 1);
	relaunch_id[sizeof(relaunch_id) - 1] = 0;
	k_mutex_unlock(&app_lock);
	k_work_submit(&relaunch_work);
	LOG_INF("system ui: booting %s", CONFIG_ASTER_SYSTEM_UI);
#endif
}

static void relaunch_policy_after(const char *exited_id)
{
	const bool ui_set = sizeof(CONFIG_ASTER_SYSTEM_UI) > 1;

	k_mutex_lock(&app_lock, K_FOREVER);
	bool handoff = relaunch_id[0] != 0; /* aster_appmgr_start set a target */
	if (!handoff && ui_set && strcmp(exited_id, CONFIG_ASTER_SYSTEM_UI) != 0) {
		/* normal app quit -> return home to the system UI */
		strncpy(relaunch_id, CONFIG_ASTER_SYSTEM_UI, sizeof(relaunch_id) - 1);
		relaunch_id[sizeof(relaunch_id) - 1] = 0;
		handoff = true;
	}
	bool submit = handoff && relaunch_id[0] != 0;
	k_mutex_unlock(&app_lock);

	if (submit) {
		k_work_submit(&relaunch_work);
	}
}

/* clean self-exit requested by the app (aster_app_exit): not a crash.
 * wasm_runtime_terminate aborts the in-flight wasm call with a "terminated
 * by user" exception so an app cannot run past aster_app_exit(). */
void aster_runtime_exit(int32_t code)
{
	if (current) {
		current->exit_clean = true;
		current->exit_code = (uint32_t)code;
		current->quit = true;
		if (current->module_inst) {
			wasm_runtime_terminate(current->module_inst);
		}
	}
}

/* legacy hook: native code aborting the app == clean exit */
void aster_runtime_terminate(void)
{
	aster_runtime_exit(0);
}

bool aster_runtime_power_busy(void)
{
	return current != NULL || worker_pending != NULL;
}
