/* SPDX-License-Identifier: MIT
 * Audio ABI adapted from systems/zephyr/runtime/aster_native.c. Platform calls
 * reuse the original player; owner, memory and sandbox helpers use the IDF VM.
 */
#include "aster_device.h"
#include <zephyr/kernel.h>
#include <aster/aster.h>
#include <wasm_export.h>
#include "aster_platform.h"
#include "aster_storage.h"
#include "aster_perms.h"
#include "aster_player_service.h"
#include "files.h"
#include <string.h>
#include <errno.h>
extern bool aster_sysinfo_has_feature(uint32_t bit);

typedef struct {
	uint32_t audio_capture_handle;
	uint32_t audio_stream_handle;
	uint32_t mapped_permissions, file_permissions, player_permissions;
	bool player_revoked;
} aster_app_ctx_t;

static aster_app_ctx_t context;

static aster_app_ctx_t *ctx_of(wasm_exec_env_t env)
{
	(void)env;
	return &context;
}

static bool aster_ctx_perm(aster_app_ctx_t *ctx, uint32_t p)
{
	(void)ctx;
	return aster_idf_has_permission(p);
}

static uint8_t *buf(wasm_exec_env_t env, uint32_t off, uint32_t n)
{
	wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
	uint64_t end;
	if (!off || !n || !wasm_runtime_get_app_addr_range(inst, off, NULL, &end) ||
	    (uint64_t)off + n > end)
		return NULL;
	return wasm_runtime_addr_app_to_native(inst, off);
}

static int app_str(wasm_exec_env_t env, uint32_t off, uint32_t len, char *out, size_t cap)
{
	if (!len || len >= cap)
		return -1;
	const char *p = (const char *)buf(env, off, len);
	if (!p || memchr(p, 0, len))
		return -1;
	memcpy(out, p, len);
	out[len] = 0;
	return 0;
}

static int sandbox_map(aster_app_ctx_t *ctx, const char *path, char *out, size_t size)
{
	uint32_t required = aster_idf_path_permissions(path);
	if (!aster_idf_has_permission(required))
		return -EPERM;
	if (strchr(path, ':') || strchr(path, '\\'))
		return -EPERM;
	ctx->mapped_permissions = required;
	return aster_storage_sandbox(out, size, aster_idf_app_identity(), path, required);
}

/* ============ audio (ABI 1.6 PCM, 1.7 volume/session, 1.8 MP3, 1.9 file) ============ */

static int32_t audio_out_gate(void)
{
	return aster_sysinfo_has_feature(ASTER_FEATURE_AUDIO_OUTPUT) ? ASTER_OK : ASTER_ENODEV;
}

static int32_t audio_in_gate(void)
{
	return aster_sysinfo_has_feature(ASTER_FEATURE_AUDIO_INPUT) ? ASTER_OK : ASTER_ENODEV;
}

#if IS_ENABLED(CONFIG_ASTER_AUDIO)
static int32_t map_audio_err(int err)
{
	if (err == 0) {
		return ASTER_OK;
	}
	if (err == -EINVAL) {
		return ASTER_EINVAL;
	}
	if (err == -ENODEV) {
		return ASTER_ENODEV;
	}
	if (err == -EBUSY) {
		return ASTER_EBUSY;
	}
	if (err == -EAGAIN) {
		return ASTER_ESTATE;
	}
	if (err == -ENOMEM) {
		return ASTER_ENOMEM;
	}
	if (err == -ENOENT) {
		return ASTER_ENOENT;
	}
	if (err == -ETIMEDOUT) {
		return ASTER_ETIMEDOUT;
	}
	return ASTER_EIO;
}
#endif

/* 2.0 removed n_audio_play with its import: playback goes through the
 * background session (start_file). aster_audio_record remains the blocking one-shot convenience call.
 *
 * 3.2 restores n_audio_get_info, which 2.0 dropped on the grounds that the
 * format was fixed by constants. It is fixed, but per *board*, and an app is
 * compiled once and installed anywhere: the ASTER_AUDIO_* macros it used to
 * read were a number that is wrong on every board but one. Asking is the
 * only answer that survives a codec change. */
static int32_t audio_frame_bytes(uint32_t *frame)
{
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	uint32_t rate, ch, bits;

	if (aster_plat_audio_info(&rate, &ch, &bits) == 0) {
		*frame = ch * (bits / 8u);
		return ASTER_OK;
	}
#endif
	*frame = 0;
	return ASTER_ENODEV; /* capability bit without a driver behind it */
}

static int32_t n_audio_get_info(wasm_exec_env_t env, uint32_t off, uint32_t info_size)
{
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
	/* Same forward-compat shape as get_state below: size + version are the
	 * contract, so they are the floor, and a caller built against an older
	 * (shorter) struct gets the prefix it knows. */
	if (info_size < 8) {
		return ASTER_EINVAL;
	}
	size_t n = info_size < sizeof(aster_audio_info_t) ? info_size : sizeof(aster_audio_info_t);
	uint8_t *dst = buf(env, off, n);
	if (!dst) {
		return ASTER_EINVAL;
	}
	aster_audio_info_t info = {
	        .size = sizeof(aster_audio_info_t),
	        .version = 1,
	};
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	uint32_t rate, ch, bits;

	if (aster_plat_audio_info(&rate, &ch, &bits) != 0) {
		return ASTER_ENODEV;
	}
	info.sample_rate = rate;
	info.channels = ch;
	info.bits = bits;
	info.flags = 0;
#else
	return ASTER_ENODEV;
#endif
	memcpy(dst, &info, n);
	return ASTER_OK;
}

#include "../../../zephyr/runtime/aster_audio_stream_bridge.inc"

static int32_t n_audio_record(wasm_exec_env_t env, uint32_t off, uint32_t size)
{
	int32_t e = audio_in_gate();
	uint32_t frame;

	if (e != ASTER_OK) {
		return e;
	}
	e = audio_frame_bytes(&frame);
	if (e != ASTER_OK) {
		return e;
	}
	if (size == 0 || (size % frame) != 0) {
		return ASTER_EINVAL;
	}
	uint8_t *dst = buf(env, off, size);
	if (!dst) {
		return ASTER_EINVAL;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_record(dst, size));
#else
	ARG_UNUSED(dst);
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_set_volume(wasm_exec_env_t env, int32_t percent)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_set_volume(percent));
#else
	ARG_UNUSED(percent);
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_get_volume(wasm_exec_env_t env)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return aster_plat_audio_get_volume();
#else
	return ASTER_ENODEV;
#endif
}

/* 2.0: n_audio_start removed — the 2 MiB in-memory copy route is superseded
 * by start_file streaming (`hw audio` plays via aster_plat_audio_start_path). */

static int32_t n_audio_start_file(wasm_exec_env_t env, uint32_t off, uint32_t len)
{
	int32_t e = audio_out_gate();
	aster_app_ctx_t *ctx;
	char apath[160];
	char real[256];

	if (e != ASTER_OK) {
		return e;
	}
	ctx = ctx_of(env);
	if (!ctx) {
		return ASTER_EINVAL;
	}
	if (!aster_ctx_perm(ctx, ASTER_PERM_FS)) {
		return ASTER_EPERM;
	}
	if (app_str(env, off, len, apath, sizeof(apath)) < 0) {
		return ASTER_EINVAL;
	}
	if (sandbox_map(ctx, apath, real, sizeof(real)) != 0) {
		return ASTER_EPERM;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	int rc = aster_plat_audio_start_path(real);
	if (!rc)
		ctx->file_permissions = ctx->mapped_permissions;
	return map_audio_err(rc);
#else
	ARG_UNUSED(real);
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_effect_load(wasm_exec_env_t env, uint32_t off, uint32_t len)
{
	int32_t e = audio_out_gate();
	aster_app_ctx_t *ctx;
	char apath[160];
	char real[256];

	if (e != ASTER_OK) {
		return e;
	}
	ctx = ctx_of(env);
	if (!ctx || !aster_ctx_perm(ctx, ASTER_PERM_FS)) {
		return ASTER_EPERM;
	}
	if (app_str(env, off, len, apath, sizeof(apath)) < 0)
		return ASTER_EINVAL;
	int rc = sandbox_map(ctx, apath, real, sizeof(real));
	if (rc)
		return rc == -EPERM ? ASTER_EPERM : ASTER_EINVAL;
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	int handle = aster_plat_audio_effect_load(real);
	return handle > 0 ? handle : map_audio_err(handle);
#else
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_effect_load_memory(wasm_exec_env_t env, uint32_t off, uint32_t len)
{
	int32_t e = audio_out_gate();
	if (e != ASTER_OK)
		return e;
	if (!ctx_of(env) || len < 12 || len > 69632)
		return ASTER_EINVAL;
	const void *data = buf(env, off, len);
	if (!data)
		return ASTER_EINVAL;
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	int h = aster_plat_audio_effect_load_memory(data, len);
	return h > 0 ? h : map_audio_err(h);
#else
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_effect_play(wasm_exec_env_t env, uint32_t handle)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_effect_play(handle));
#else
	return ASTER_ENODEV;
#endif
}

/* Copy versioned guest descriptors before entering the audio service. */
static int32_t n_audio_effect_play_ex(wasm_exec_env_t env, uint32_t handle, uint32_t off,
                                      uint32_t size)
{
	int32_t e = audio_out_gate();
	if (e != ASTER_OK)
		return e;
	if (size != sizeof(aster_audio_effect_play_desc_t))
		return ASTER_EINVAL;
	const void *src = buf(env, off, size);
	if (!src)
		return ASTER_EINVAL;
	aster_audio_effect_play_desc_t d;
	memcpy(&d, src, sizeof(d));
	if (d.size != size || d.version != 1)
		return ASTER_EINVAL;
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_effect_play_ex(handle, &d));
#else
	ARG_UNUSED(handle);
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_effect_set_params(wasm_exec_env_t env, uint32_t handle, uint32_t off,
                                         uint32_t size)
{
	int32_t e = audio_out_gate();
	if (e != ASTER_OK)
		return e;
	if (size != sizeof(aster_audio_effect_params_t))
		return ASTER_EINVAL;
	const void *src = buf(env, off, size);
	if (!src)
		return ASTER_EINVAL;
	aster_audio_effect_params_t p;
	memcpy(&p, src, sizeof(p));
	if (p.size != size || p.version != 1)
		return ASTER_EINVAL;
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_effect_set_params(handle, &p));
#else
	ARG_UNUSED(handle);
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_effect_stop(wasm_exec_env_t env, uint32_t handle, uint32_t ms)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK)
		return e;
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_effect_stop(handle, ms));
#else
	ARG_UNUSED(handle);
	ARG_UNUSED(ms);
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_effect_unload(wasm_exec_env_t env, uint32_t handle)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_effect_unload(handle));
#else
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_pause(wasm_exec_env_t env)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_pause());
#else
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_resume(wasm_exec_env_t env)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_resume());
#else
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_stop(wasm_exec_env_t env)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	int rc = aster_plat_audio_stop();
	if (!rc)
		context.file_permissions = 0;
	return map_audio_err(rc);
#else
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_get_state(wasm_exec_env_t env, uint32_t off, uint32_t st_size)
{
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
	if (st_size < 8) {
		return ASTER_EINVAL;
	}
	size_t n = st_size < sizeof(aster_audio_state_t) ? st_size : sizeof(aster_audio_state_t);
	uint8_t *dst = buf(env, off, n);
	if (!dst) {
		return ASTER_EINVAL;
	}
	aster_audio_state_t st = {
	        .size = sizeof(aster_audio_state_t),
	        .version = 2,
	};
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	(void)aster_plat_audio_get_state(&st.state, &st.bytes_total, &st.bytes_done, &st.volume);
	(void)aster_plat_audio_get_clock(&st.msec_done, &st.msec_total);
#else
	return ASTER_ENODEV;
#endif
	memcpy(dst, &st, n);
	return ASTER_OK;
}

static int32_t n_audio_seek(wasm_exec_env_t env, uint32_t msec)
{
	ARG_UNUSED(env);
	int32_t e = audio_out_gate();
	if (e != ASTER_OK) {
		return e;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	return map_audio_err(aster_plat_audio_seek(msec));
#else
	ARG_UNUSED(msec);
	return ASTER_ENODEV;
#endif
}

static int32_t n_audio_get_lyrics(wasm_exec_env_t env, uint32_t off, uint32_t size)
{
	int32_t e = audio_out_gate();
	char *dst;

	if (e != ASTER_OK) {
		return e;
	}
	if (size == 0) {
		return ASTER_EINVAL;
	}
	dst = (char *)buf(env, off, size);
	if (!dst) {
		return ASTER_EINVAL;
	}
#if IS_ENABLED(CONFIG_ASTER_AUDIO)
	{
		int n = aster_plat_audio_get_lyrics(dst, size);

		if (n < 0) {
			return map_audio_err(n);
		}
		return (int32_t)n;
	}
#else
	ARG_UNUSED(dst);
	return ASTER_ENODEV;
#endif
}

void aster_idf_audio_revoke(uint32_t revoked)
{
	if ((revoked & ASTER_PERM_MIC) && context.audio_capture_handle) {
		(void)aster_device_audio_capture_close(context.audio_capture_handle);
		context.audio_capture_handle = 0;
	}
	if (context.file_permissions & revoked) {
		/* The original file may already have yielded to a compressed stream,
		 * an idle session (zero bytes), or an effects-only mixer (one byte). */
		uint32_t total = 0;
		if (!context.audio_stream_handle &&
		    !aster_plat_audio_get_state(NULL, &total, NULL, NULL) && total > 1)
			(void)aster_plat_audio_stop();
		context.file_permissions = 0;
	}
	if (context.player_permissions & revoked) {
		aster_player_request_t stop = {
			.size = sizeof(stop), .version = 1, .command = ASTER_PLAYER_STOP};
		(void)aster_player_service_control(&stop);
		context.player_permissions = 0;
		context.player_revoked = true;
	}
}

void aster_idf_audio_cleanup(void)
{
	aster_native_release_audio_stream(&context);
	aster_plat_audio_stop();
	aster_plat_audio_effect_reset();
	memset(&context, 0, sizeof(context));
}

/* Track successful PLAY_FILE requests from this VM only. The player bridge
 * passes its validated, sandboxed request here, never shared guest memory.
 * SEEK can reopen even a finished file, so retire it until the next open. */
static int player_control(const aster_player_request_t *request)
{
	if (request->command == ASTER_PLAYER_SEEK) {
		if (context.player_revoked)
			return ASTER_EBADF;
		if (context.player_permissions && !aster_idf_has_permission(context.player_permissions))
			return ASTER_EPERM;
	}
	int rc = aster_player_service_control(request);
	if (!rc && request->command == ASTER_PLAYER_PLAY_FILE) {
		context.player_permissions = context.mapped_permissions;
		context.player_revoked = false;
	}
	return rc;
}

#define aster_player_service_control player_control
#include "aster_player_native.inc"
#undef aster_player_service_control
#include "services.h"

int32_t aster_idf_svc_audio(SVC_PARAMS)
{
    switch (route) {
    SVC_CASE(2, aster_player_bt_list, n_player_bt_list);
    SVC_CASE(2, aster_player_get_info, n_player_get_info);
    SVC_CASE(2, aster_player_control, n_player_control);
    SVC_CASE(2, aster_audio_get_info, n_audio_get_info);
    SVC_CASE(2, aster_audio_get_lyrics, n_audio_get_lyrics);
    SVC_CASE(2, aster_audio_get_state, n_audio_get_state);
    SVC_CASE(0, aster_audio_get_volume, n_audio_get_volume);
    SVC_CASE(2, aster_audio_effect_load, n_audio_effect_load);
    SVC_CASE(2, aster_audio_effect_load_memory, n_audio_effect_load_memory);
    SVC_CASE(1, aster_audio_effect_play, n_audio_effect_play);
    SVC_CASE(3, aster_audio_effect_play_ex, n_audio_effect_play_ex);
    SVC_CASE(3, aster_audio_effect_set_params, n_audio_effect_set_params);
    SVC_CASE(2, aster_audio_effect_stop, n_audio_effect_stop);
    SVC_CASE(1, aster_audio_effect_unload, n_audio_effect_unload);
    SVC_CASE(0, aster_audio_pause, n_audio_pause);
    SVC_CASE(2, aster_audio_capture_open, n_audio_capture_open);
    SVC_CASE(3, aster_audio_capture_read, n_audio_capture_read);
    SVC_CASE(1, aster_audio_capture_finish, n_audio_capture_finish);
    SVC_CASE(1, aster_audio_capture_close, n_audio_capture_close);
    SVC_CASE(2, aster_audio_record, n_audio_record);
    SVC_CASE(0, aster_audio_resume, n_audio_resume);
    SVC_CASE(1, aster_audio_seek, n_audio_seek);
    SVC_CASE(1, aster_audio_set_volume, n_audio_set_volume);
    SVC_CASE(2, aster_audio_start_file, n_audio_start_file);
    SVC_CASE(1, aster_audio_stream_open, n_audio_stream_open);
    SVC_CASE(3, aster_audio_stream_write, n_audio_stream_write);
    SVC_CASE(1, aster_audio_stream_finish, n_audio_stream_finish);
    SVC_CASE(3, aster_audio_stream_status, n_audio_stream_status);
    SVC_CASE(1, aster_audio_stream_close, n_audio_stream_close);
    SVC_CASE(0, aster_audio_stop, n_audio_stop);
    default: return ASTER_ENOTSUP;
    }
}
