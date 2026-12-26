/* SPDX-License-Identifier: MIT
 * Aster ABI 5.0 service dispatch. All fields are little-endian wasm32 words.
 */
#ifndef ASTER_SERVICE_ABI_H
#define ASTER_SERVICE_ABI_H

#include <aster/error.h>
#include <aster/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One source of truth for domain ownership, service IDs and operation masks.
 * ID zero is reserved. A port may expose a subset of each mask. */
#define ASTER_SERVICE_MAP(X) \
	X(1, CORE, aster_sys_call, 0x1eu) \
	X(2, PCM, aster_media_call, 0x3eu) \
	X(3, SYSTEM, aster_sys_call, 0x3eu) \
	X(4, APPS, aster_sys_call, 0x3eu) \
	X(5, AUDIO, aster_media_call, 0x7ffffffeu) \
	X(6, CLOCK, aster_sys_call, 0x2u) \
	X(7, DEVICES, aster_hw_call, 0xfeu) \
	X(8, FILES, aster_storage_call, 0x7ffeu) \
	X(9, GRAPHICS, aster_gfx_call, 0x1ffeu) \
	X(10, IMAGES, aster_gfx_call, 0x6u) \
	X(11, NETWORK, aster_net_call, 0x7eu) \
	X(12, TIMERS, aster_sys_call, 0x6u) \
	X(13, WIFI, aster_net_call, 0x1feu) \
	X(14, RASTER, aster_gfx_call, 0xeu) \
	X(15, INPUT, aster_hw_call, 0x6u) \
	X(16, LAUNCH, aster_sys_call, 0x1eu) \
	X(17, CAMERA_STREAM, aster_hw_call, 0x1eu) \
	X(18, IME, aster_sys_call, 0xeu)
#define ASTER_DOMAIN_MAP(X) \
	X(aster_sys_call) \
	X(aster_storage_call) \
	X(aster_hw_call) \
	X(aster_gfx_call) \
	X(aster_media_call) \
	X(aster_net_call)

#define ASTER_SERVICE_ID(id, label, gate, mask) ASTER_SVC_##label = id,
enum {
	ASTER_SERVICE_MAP(ASTER_SERVICE_ID)
	ASTER_SVC_MAJOR = 1,
	ASTER_SVC_QUERY = 1,
	ASTER_SVC_NOW_MS = 2,
	ASTER_SVC_LOG = 3,
	ASTER_SVC_EXIT = 4,
	ASTER_PCM_OPEN = 1,
	ASTER_PCM_WRITE = 2,
	ASTER_PCM_STATUS = 3,
	ASTER_PCM_FINISH = 4,
	ASTER_PCM_CLOSE = 5,
};

enum {
	ASTER_PCM_PREFILL = 1,
	ASTER_PCM_PLAYING = 2,
	ASTER_PCM_DRAINING = 3,
	ASTER_PCM_DRAINED = 4,
	ASTER_PCM_ERROR = 5,
};

typedef struct {
	/* op_mask bit N means operation N is available. */
	uint32_t major, minor, op_mask, max_io_bytes;
} aster_svc_info_t;

typedef struct {
	/* S16LE, 16000/24000/32000/44100/48000 Hz, mono or stereo.
	 * Capacity 256..4096 frames, prefill 1..capacity_frames. */
	uint32_t rate, channels, capacity_frames, prefill_frames;
} aster_pcm_config_t;

typedef struct {
	uint32_t state, capacity_frames, queued_frames, accepted_frames;
	uint32_t consumed_frames, underruns, output_rate;
	int32_t last_error;
} aster_pcm_status_t;

#if defined(__cplusplus)
#define ASTER_SERVICE_ASSERT static_assert
#else
#define ASTER_SERVICE_ASSERT _Static_assert
#endif
ASTER_SERVICE_ASSERT(sizeof(aster_svc_info_t) == 16, "service reply layout");
ASTER_SERVICE_ASSERT(sizeof(aster_pcm_config_t) == 16, "PCM configuration layout");
ASTER_SERVICE_ASSERT(sizeof(aster_pcm_status_t) == 32, "PCM status layout");
#undef ASTER_SERVICE_ASSERT

#define ASTER_ROUTE(sid, op) (((uint32_t)(sid) << 16) | (ASTER_SVC_MAJOR << 8) | (op))

/* sid is 16 bits, major and op are each 8 bits. */
static inline uint32_t aster_svc_route(uint16_t sid, uint8_t major, uint8_t op)
{
	return ((uint32_t)sid << 16) | ((uint32_t)major << 8) | op;
}

#if defined(__wasm32__)
/* Every domain uses the same six i32 registers. Select the import at
 * compile time; unused domains generate no import or guest dispatch code. */
#define ASTER_IMPORT(gate) ASTER_I(#gate) int32_t gate(uint32_t, uint32_t, uint32_t, \
						       uint32_t, uint32_t, uint32_t);
ASTER_DOMAIN_MAP(ASTER_IMPORT)
#undef ASTER_IMPORT
#define ASTER_BIND(id, label, gate, mask) \
	static inline int32_t aster_invoke_##id(uint32_t route, uint32_t a, uint32_t b, \
						uint32_t c, uint32_t d, uint32_t e) \
	{ return gate(route, a, b, c, d, e); }
ASTER_SERVICE_MAP(ASTER_BIND)
#undef ASTER_BIND

/* Buffer routes require disjoint spans. Absent spans must be (0, 0). */
#define ASTER_BUFFER(gate, sid, op, h, src, len, dst, cap) \
	gate(ASTER_ROUTE(sid, op), h, (uintptr_t)(src), len, (uintptr_t)(dst), cap)

/* Unknown service: ASTER_ENOTSUP. Incompatible version: ASTER_EABI. */
static inline int32_t aster_svc_query(uint32_t sid, uint32_t major, uint32_t min_minor,
				      aster_svc_info_t *info)
{
	const uint32_t request[] = {sid, major, min_minor};
	return ASTER_BUFFER(aster_sys_call, ASTER_SVC_CORE, ASTER_SVC_QUERY, 0, request, sizeof(request),
			      info, sizeof(*info));
}

/* 1..256 UTF-8 bytes, excluding the terminator. */
static inline int32_t aster_svc_log(const char *msg, uint32_t bytes)
{
	return ASTER_BUFFER(aster_sys_call, ASTER_SVC_CORE, ASTER_SVC_LOG, 0, msg, bytes, 0, 0);
}

static inline int32_t aster_svc_exit(int32_t code)
{
	return ASTER_BUFFER(aster_sys_call, ASTER_SVC_CORE, ASTER_SVC_EXIT, 0, &code, sizeof(code), 0, 0);
}

/* Requires permission "pcm". On success *handle is positive. */
static inline int32_t aster_pcm_open(const aster_pcm_config_t *config, aster_handle_t *handle)
{
	return ASTER_BUFFER(aster_media_call, ASTER_SVC_PCM, ASTER_PCM_OPEN, 0, config, sizeof(*config),
			      handle, sizeof(*handle));
}

/* Interleaved S16LE, at most 4096 bytes. Advance only by the returned byte
 * count. Retry ASTER_EAGAIN from a later event, without spinning. */
static inline int32_t aster_pcm_write(aster_handle_t handle, const int16_t *pcm, uint32_t bytes)
{
	return ASTER_BUFFER(aster_media_call, ASTER_SVC_PCM, ASTER_PCM_WRITE, handle, pcm, bytes, 0, 0);
}

static inline int32_t aster_pcm_status(aster_handle_t handle, aster_pcm_status_t *status)
{
	return ASTER_BUFFER(aster_media_call, ASTER_SVC_PCM, ASTER_PCM_STATUS, handle, 0, 0,
			      status, sizeof(*status));
}

/* Request drain. Wait for ASTER_PCM_DRAINED before closing to play the tail. */
static inline int32_t aster_pcm_finish(aster_handle_t handle)
{
	return ASTER_BUFFER(aster_media_call, ASTER_SVC_PCM, ASTER_PCM_FINISH, handle, 0, 0, 0, 0);
}

static inline int32_t aster_pcm_close(aster_handle_t handle)
{
	return ASTER_BUFFER(aster_media_call, ASTER_SVC_PCM, ASTER_PCM_CLOSE, handle, 0, 0, 0, 0);
}

#endif /* __wasm32__ */
/* The public C declarations also define the numeric routes used by the
 * native handlers. Short calls fit in registers. Only long drawing commands
 * need a temporary array in guest memory. */
#if defined(__wasm32__)
#define ASTER_WORD(v) ((uint32_t)(uintptr_t)(v))
#define ASTER_ARGS_0() 0, 0, 0, 0, 0
#define ASTER_ARGS_1(a) ASTER_WORD(a), 0, 0, 0, 0
#define ASTER_ARGS_2(a,b) ASTER_WORD(a), ASTER_WORD(b), 0, 0, 0
#define ASTER_ARGS_3(a,b,c) ASTER_WORD(a), ASTER_WORD(b), ASTER_WORD(c), 0, 0
#define ASTER_ARGS_4(a,b,c,d) ASTER_WORD(a), ASTER_WORD(b), ASTER_WORD(c), ASTER_WORD(d), 0
#define ASTER_WORDS_7(a,b,c,d,e,f,g) ASTER_WORD(a), ASTER_WORD(b), ASTER_WORD(c), \
	ASTER_WORD(d), ASTER_WORD(e), ASTER_WORD(f), ASTER_WORD(g)
#define ASTER_WORDS_9(a,b,c,d,e,f,g,h,i) ASTER_WORDS_7(a,b,c,d,e,f,g), ASTER_WORD(h), ASTER_WORD(i)
#define ASTER_SHORT(sid, op, n, args) return aster_invoke_##sid(ASTER_ROUTE(sid, op), ASTER_ARGS_##n args)
#define ASTER_LONG(sid, op, n, args) const uint32_t words[] = { ASTER_WORDS_##n args }; \
	return aster_invoke_##sid(ASTER_ROUTE(sid, op), 0, (uintptr_t)words, sizeof(words), 0, 0)
#define ASTER_INVOKE_0 ASTER_SHORT
#define ASTER_INVOKE_1 ASTER_SHORT
#define ASTER_INVOKE_2 ASTER_SHORT
#define ASTER_INVOKE_3 ASTER_SHORT
#define ASTER_INVOKE_4 ASTER_SHORT
#define ASTER_INVOKE_7 ASTER_LONG
#define ASTER_INVOKE_9 ASTER_LONG
#define ASTER_API(sid, op, n, ret, name, params, args) \
	static inline ret name params { ASTER_INVOKE_##n(sid, op, n, args); }
#else
#if defined(ESP_PLATFORM) || defined(__ZEPHYR__)
#define ASTER_DECLARE(ret, name, params)
#else
#define ASTER_DECLARE(ret, name, params) ret name params
#endif
#define ASTER_API(sid, op, n, ret, name, params, args) \
	enum { ASTER_OP_##name = ASTER_ROUTE(sid, op), ASTER_ARGC_##name = n }; ASTER_DECLARE(ret, name, params)
#endif

#ifdef __cplusplus
}
#endif
#endif
