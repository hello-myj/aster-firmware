/* SPDX-License-Identifier: MIT
 * Discover the board format with aster_audio_get_info().
 * Capture requires the mic permission and the audio-in capability.
 * Live PCM output uses service 2 and the pcm permission.
 * The audio service also handles playback, effects and UTF-8 lyrics.
 */
#ifndef ASTER_AUDIO_H
#define ASTER_AUDIO_H

#include "services.h"

#define ASTER_AUDIO_IDLE    0u
#define ASTER_AUDIO_PLAYING 1u
#define ASTER_AUDIO_PAUSED  2u

/* Raw PCM/record format (asked for with aster_audio_get_info). MP3
 * playback may use its source rate without changing this input contract. The reference
 * port answers 16000/2/16 -- little-endian signed 16-bit, interleaved stereo
 * -- but read it from here rather than assuming: another board's codec may
 * run at 48 kHz, and its samples are the ones your buffer will meet. */
typedef struct {
	uint32_t size;        /* sizeof(aster_audio_info_t) */
	uint32_t version;     /* 1 */
	uint32_t sample_rate; /* Hz */
	uint32_t channels;
	uint32_t bits;
	uint32_t flags;       /* reserved, V1 = 0 */
} aster_audio_info_t;

typedef struct {
	uint32_t size;        /* sizeof(aster_audio_state_t) */
	uint32_t version;     /* 1: bytes; 2: + msec_done/msec_total */
	uint32_t state;       /* ASTER_AUDIO_IDLE / PLAYING / PAUSED */
	uint32_t bytes_total;
	uint32_t bytes_done;
	uint32_t volume;      /* 0..100 */
	uint32_t msec_done;   /* [1.13] elapsed, output PCM clock */
	uint32_t msec_total;  /* [1.13] duration estimate, 0 if unknown */
} aster_audio_state_t;

/* ---- 3.2 ---- */

/* Fill `info` with this board's native PCM format (`size` is
 * sizeof(aster_audio_info_t); a shorter size is accepted and filled as far as
 * it goes). Returns ASTER_OK, ASTER_EINVAL, or ASTER_ENODEV (no audio out). Use it
 * to size buffers and to convert byte counts to milliseconds; do not assume
 * 16 kHz stereo. */
ASTER_API(5, 4, 2, int32_t, aster_audio_get_info,
	  (aster_audio_info_t *info, uint32_t size), (info, size));

/* ---- 1.7 ---- */

/* DAC volume 0..100 (0 = mute). The quality ES8311 port caps DAC gain at
 * +6 dB at 100. This is a loudness control,
 * not a linear amplitude scale. Applies immediately. */
ASTER_API(5, 23, 1, int32_t, aster_audio_set_volume, (int32_t percent), (percent));
/* Returns 0..100, or a negative aster_error_t. */
ASTER_API(5, 7, 0, int32_t, aster_audio_get_volume, (void), ());

/* Record into `pcm` until `size` bytes are filled (blocking; same PCM
 * contract as playback). Returns ASTER_OK, ASTER_ENODEV (no input), ASTER_EINVAL,
 * ASTER_EBUSY, or ASTER_EIO. */
ASTER_API(5, 20, 2, int32_t, aster_audio_record, (uint8_t *pcm, uint32_t size), (pcm, size));

/* ABI 4.6. Optional continuous input. Open returns an APP-owned positive
 * handle and the actual interleaved PCM format. Read copies whole frames and
 * returns bytes, EAGAIN while waiting, or 0 after finish and drain. The stream
 * stops on overflow (ENOSPC after the contiguous prefix has been consumed).
 * Its time base is frames read / sample_rate. Finish requests a graceful stop;
 * close also works without finish and discards unread frames. */
ASTER_API(5, 16, 2, int32_t, aster_audio_capture_open,
	  (aster_audio_info_t *info, uint32_t size), (info, size));
ASTER_API(5, 17, 3, int32_t, aster_audio_capture_read,
	  (uint32_t handle, uint8_t *pcm, uint32_t size), (handle, pcm, size));
ASTER_API(5, 18, 1, int32_t, aster_audio_capture_finish, (uint32_t handle), (handle));
ASTER_API(5, 19, 1, int32_t, aster_audio_capture_close, (uint32_t handle), (handle));

/* Stream a sandboxed path in the background (WAV/PCM/MP3). Replaces any
 * current session. Typical library root is "/music/…" → /SD:/music.
 * Needs AUDIO_OUTPUT plus the `fs` permission. Returns ASTER_OK, ASTER_ENODEV,
 * ASTER_EPERM, ASTER_EINVAL, ASTER_ENOENT, or ASTER_EIO. */
ASTER_API(5, 24, 2, int32_t, aster_audio_start_file,
	  (const char *path, uint32_t path_len), (path, path_len));

/* ABI 3.4: preload up to four short PCM16 WAV effects
 * (max 64 KiB each) from a sandboxed path before starting music. ABI 4.1
 * accepts mono/stereo, 8..48 kHz and RIFF ancillary chunks. Returns a
 * positive handle or ASTER_* error. play mixes one effect into the current
 * background stream without replacing it, or plays over silence when idle.
 * Different handles play together; replaying one handle restarts that cue.
 * Unload releases its PSRAM copy.
 * load requires the fs permission. */
ASTER_API(5, 8, 2, int32_t, aster_audio_effect_load,
	  (const char *path, uint32_t path_len), (path, path_len));
/* ABI 4.2, audio-effects-memory. Copies a bounded RIFF PCM16 WAV from
 * Guest memory before returning. Container <=69632B, PCM <=65536B;
 * mono/stereo 8..48kHz, same four shared effect handles. No fs permission. */
ASTER_API(5, 9, 2, int32_t, aster_audio_effect_load_memory,
	  (const void *wav, uint32_t wav_bytes), (wav, wav_bytes));
ASTER_API(5, 10, 1, int32_t, aster_audio_effect_play, (uint32_t handle), (handle));
ASTER_API(5, 14, 1, int32_t, aster_audio_effect_unload, (uint32_t handle), (handle));

/* ABI 4.1. A frame is a complete source L/R group, not a byte or channel.
 * LOOP plays the intro from frame zero, then loops [start,end). End=0 means
 * the full source. Crossfade overlaps the tail/head and wraps to start+fade;
 * its steady-state period is end-start-crossfade source frames. */
#define ASTER_AUDIO_EFFECT_F_LOOP 1u
typedef struct {
	uint32_t size, version; /* 36, 1 */
	uint32_t flags, loop_start_frame, loop_end_frame, crossfade_frames;
	uint32_t pitch_q16, gain_q16, fade_in_ms;
} aster_audio_effect_play_desc_t;
typedef struct {
	uint32_t size, version; /* 20, 1 */
	uint32_t pitch_q16, gain_q16, ramp_ms;
} aster_audio_effect_params_t;

/* Pitch 32768..131072, gain 0..65536; fades/ramps 0..1000ms. Unknown bits,
 * invalid structures/ranges fail. Nonloop descriptors require loop fields=0.
 * play_ex restarts; set_params never resets phase. Gain zero keeps advancing.
 * stop is idempotent for a valid loaded handle; unload detaches safely. */
ASTER_API(5, 11, 3, int32_t, aster_audio_effect_play_ex,
	  (uint32_t handle, const aster_audio_effect_play_desc_t *desc, uint32_t size), (handle, desc, size));
ASTER_API(5, 12, 3, int32_t, aster_audio_effect_set_params,
	  (uint32_t handle, const aster_audio_effect_params_t *params, uint32_t size), (handle, params, size));
ASTER_API(5, 13, 2, int32_t, aster_audio_effect_stop,
	  (uint32_t handle, uint32_t fade_out_ms), (handle, fade_out_ms));

ASTER_API(5, 15, 0, int32_t, aster_audio_pause, (void), ());   /* ESTATE if idle */
ASTER_API(5, 21, 0, int32_t, aster_audio_resume, (void), ()); /* ESTATE if idle */
ASTER_API(5, 30, 0, int32_t, aster_audio_stop, (void), ());     /* OK if already idle */

ASTER_API(5, 6, 2, int32_t, aster_audio_get_state,
	  (aster_audio_state_t *st, uint32_t size), (st, size));

/* ---- 1.13 ---- */

/* Jump the background session to `msec` from the start (clamped). WAV/PCM
 * is sample-accurate; MP3 is a byte-proportional estimate. ASTER_ESTATE if
 * idle. */
ASTER_API(5, 22, 1, int32_t, aster_audio_seek, (uint32_t msec), (msec));

/* Copy UTF-8 lyrics for the current (or last started) session.
 * Returns bytes copied (0 = none), or a negative ASTER_*. */
ASTER_API(5, 5, 2, int32_t, aster_audio_get_lyrics, (char *buf, uint32_t size), (buf, size));

#endif /* ASTER_AUDIO_H */
