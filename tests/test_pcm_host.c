/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "aster_bytes.h"
#include "aster_pcm.h"
#include "aster_power.h"
#include <aster/error.h>
#include "audio_rate.h"
#include "audio_effect_engine.h"

/* Schedule calls from the producer exactly at the player's semaphore and
 * driver boundaries. No wall-clock sleeps or timing assumptions. */
#define ASTER_PLAT_AUDIO_FRAME 4
#define CONFIG_ASTER_BOARD_OSPTEK_P4 1
#define CONFIG_ASTER_AUDIO_BITS 16
#define CONFIG_ASTER_AUDIO_RATE 16000
#define EFFECT_SLOTS 4
#define AUDIO_NBLOCKS 6
#define LOG_WRN(...) ((void)0)
#define K_NO_WAIT 0
#define K_MSEC(ms) (ms)
#define K_FOREVER -1
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define I2S_DIR_TX 1
#define I2S_TRIGGER_START 1
#define I2S_TRIGGER_DRAIN 2
static int sess_mu, audio_lock, effect_mu, play_wake, tx_slab, i2s_dev, g_vol = 70;
static bool capture_owned, media_owned, effects_suspended;
static atomic_bool pcm_owned, pcm_cancel;
static struct { int state, err; bool effect_only, effect_closing, stop; size_t size, off; } sess;
static audio_effect_voice_t effects[EFFECT_SLOTS];
static struct {
	const int16_t *pcm;
	size_t frames, off;
	unsigned gain, priority;
	uint32_t fraction;
} ui_voice;
static uint32_t mixed_peak, output_rate = 48000;
static uint8_t i2s_queued;
static struct { int handle; } input_stream;
static int wake_error, activities, workers, drains, submissions, shutdowns;
static bool fail_alloc, closing;
static size_t output_block = 512;
static void (*on_wait)(void);
static void (*before_mix)(void);
static int (*on_submit)(const int16_t *);

static void sess_clear_locked(void) { assert(0); }
static int64_t k_uptime_get(void) { return 0; }
static void k_msleep(int ms) { (void)ms; assert(0); }
static int k_mutex_lock(int *mu, int wait)
{
	if (*mu) {
		assert(wait != K_FOREVER);
		return -EBUSY;
	}
	if (mu == &effect_mu && before_mix && tx_slab && !sess_mu) {
		void (*callback)(void) = before_mix;
		before_mix = NULL;
		callback();
	}
	*mu = 1;
	return 0;
}
static void k_mutex_unlock(int *mu) { assert(*mu); *mu = 0; }
static void k_sem_give(int *sem) { *sem = 1; }
static void k_sem_take(int *sem, int wait)
{
	assert(!sess_mu && !audio_lock && wait == K_FOREVER);
	if (!*sem) {
		assert(on_wait);
		on_wait();
	}
	assert(*sem);
	*sem = 0;
}
static int wake_player(void)
{
	assert(!workers && sess_mu && !audio_lock);
	workers = !wake_error;
	return wake_error;
}
int aster_power_activity_begin(void)
{
	if (closing)
		return -EBUSY;
	assert(!activities);
	activities++;
	return 0;
}
void aster_power_activity_end(void) { assert(activities == 1); activities--; }
bool aster_power_activity_closing(void) { return closing; }
static void *aster_psram_alloc(size_t n) { return fail_alloc ? NULL : malloc(n); }
static void aster_psram_free(void *p) { free(p); }
static int codecs_init(void) { assert(audio_lock && !sess_mu); return 0; }
static int enable(int vol) { assert(vol == g_vol); return 0; }
static const struct { int (*enable)(int); } aster_audio_codec = {enable};
static void pa_set(bool on) { (void)on; assert(audio_lock && !sess_mu); }
static int i2s_setup_rate(int dir, uint32_t rate)
{
	assert(dir == I2S_DIR_TX && audio_mp3_rate(rate) == 48000);
	assert(output_block <= audio_rate_block(rate));
	return 0;
}
static int k_mem_slab_alloc(int *slab, void **block, int wait)
{
	assert(slab == &tx_slab && wait == K_NO_WAIT);
	assert(!tx_slab);
	*block = malloc(output_block);
	tx_slab = *block != NULL;
	return *block ? 0 : -ENOMEM;
}
static void k_mem_slab_free(int *slab, void *block)
{
	assert(slab == &tx_slab && tx_slab);
	tx_slab = 0;
	free(block);
}
static int i2s_write(int dev, void *block, size_t size)
{
	assert(dev == i2s_dev && size == output_block);
	assert(audio_lock && !effect_mu && !sess_mu && on_submit);
	submissions++;
	int rc = on_submit(block);
	if (!rc)
		k_mem_slab_free(&tx_slab, block);
	return rc;
}
static bool tx_started;
static int i2s_trigger(int dev, int dir, int trigger)
{
	assert(dev == i2s_dev && dir == I2S_DIR_TX && audio_lock && !sess_mu);
	if (trigger == I2S_TRIGGER_START) {
		assert(!tx_started && i2s_queued);
		tx_started = true;
		return 0;
	}
	assert(trigger == I2S_TRIGGER_DRAIN && tx_started);
	uint32_t status[8];
	assert(!aster_pcm_status(status) && status[0] == 3 && !status[2]);
	drains++;
	return 0;
}
static void i2s_shutdown(void)
{
	assert(audio_lock && !sess_mu);
	tx_started = false;
	i2s_queued = 0;
	shutdowns++;
}

static int i2s_kick(bool *started, bool force);
static int i2s_submit(void *block, bool *started);
#include "audio_pcm.inc"
#include "pcm_mixer.inc"

static void run_worker(void)
{
	assert(workers == 1 && pcm_owned && activities == 1);
	pcm_worker();
	assert(!pcm_owned && !activities && !audio_lock && !sess_mu && !pcm_stream.samples);
	assert(!tx_slab && !before_mix && !effect_mu && !ui_voice.pcm);
	for (int i = 0; i < EFFECT_SLOTS; ++i)
		assert(!effects[i].playing && !effects[i].stopping);
	workers = play_wake = drains = submissions = shutdowns = 0;
	on_wait = NULL;
	on_submit = NULL;
}

static void contract(void)
{
	uint32_t st[8];
	uint8_t data[1029] = {0};
	assert(aster_pcm_open(22050, 1, 256, 1) == ASTER_EINVAL);
	assert(aster_pcm_open(48000, 3, 256, 1) == ASTER_EINVAL);
	assert(aster_pcm_open(48000, 1, 255, 1) == ASTER_EINVAL);
	assert(aster_pcm_open(48000, 1, 4097, 1) == ASTER_EINVAL);
	assert(aster_pcm_open(48000, 1, 256, 0) == ASTER_EINVAL);
	assert(aster_pcm_open(48000, 1, 256, 257) == ASTER_EINVAL);
	assert(aster_pcm_status(st) == ASTER_EBADF && aster_pcm_close() == ASTER_EBADF);
	assert(aster_pcm_finish() == ASTER_EBADF && aster_pcm_write(data, 4) == ASTER_EBADF);
	for (int i = 0; i < 6; i++) {
		capture_owned = i == 0;
		media_owned = i == 1;
		input_stream.handle = i == 2;
		sess.state = i == 3;
		audio_lock = i == 4;
		closing = i == 5;
		assert(aster_pcm_open(48000, 1, 256, 1) == ASTER_EBUSY);
	}
	closing = false;
	fail_alloc = true;
	assert(aster_pcm_open(48000, 1, 256, 1) == ASTER_ENOMEM);
	fail_alloc = false;
	wake_error = -ENOMEM;
	assert(aster_pcm_open(48000, 1, 256, 1) == ASTER_ENOMEM);
	wake_error = 0;
	assert(!pcm_owned && !activities && !workers);
	assert(!aster_pcm_open(48000, 2, 256, 256));
	assert(aster_pcm_open(16000, 1, 4096, 1) == ASTER_EBUSY);
	assert(aster_pcm_status(NULL) == ASTER_EINVAL && pcm_blocks_effects());
	assert(aster_pcm_write(data, 2) == ASTER_EINVAL);
	assert(aster_pcm_write(NULL, 4) == ASTER_EINVAL && aster_pcm_write(data, 0) == ASTER_EINVAL);
	sess_mu = 1;
	assert(aster_pcm_write(data, 4) == ASTER_EAGAIN);
	sess_mu = 0;
	/* Unaligned input, two signed extremes and a right-only signal. */
	memcpy(data + 1, (uint8_t[]){255,127,255,127, 0,128,0,128, 0,0,0,64}, 12);
	assert(aster_pcm_write(data + 1, 1028) == 1024 && !pcm_blocks_effects());
	assert(aster_pcm_write(data + 1, 4) == ASTER_EAGAIN);
	memset(data, 0, sizeof(data));
	int16_t out[6];
	pcm_render_locked(out, 3);
	assert(!memcmp(out, (int16_t[]){32767,32767,-32768,-32768,8192,8192}, sizeof(out)));
	assert(aster_pcm_write(data, 16) == 12);
	assert(!aster_pcm_status(st));
	assert(!memcmp(st, (uint32_t[]){2,256,256,259,3,0,48000,0}, sizeof(st)));
	assert(!aster_pcm_close() && aster_pcm_status(st) == ASTER_EBADF);
	run_worker();
}

static void resampling(uint32_t rate)
{
	enum { N = 1100, BLOCK = 113 };
	uint8_t input[N * 2];
	for (int i = 0; i < N; i++) {
		uint16_t value = (uint16_t)(239 * i + 125);
		input[i * 2] = (uint8_t)value;
		input[i * 2 + 1] = (uint8_t)(value >> 8);
	}
	assert(!aster_pcm_open(rate, 1, 257, 128));
	uint32_t total = (N * 48000u + rate - 1) / rate;
	uint32_t sent = 0;
	for (uint32_t base = 0; base < total; base += BLOCK) {
		if (sent < sizeof(input)) {
			int wrote = aster_pcm_write(input + sent, sizeof(input) - sent);
			assert(wrote > 0 && !(wrote % 2));
			sent += wrote;
			if (sent == sizeof(input))
				assert(!aster_pcm_finish());
		}
		int16_t out[BLOCK * 2];
		pcm_render_locked(out, BLOCK);
		for (uint32_t i = 0; i < BLOCK; i++) {
			int32_t expected = 0;
			if (base + i < total) {
				uint32_t t = (base + i) * rate;
				uint32_t j = t / 48000;
				int32_t a = aster_ld16s(input + j * 2);
				int32_t b = j + 1 == N ? a : aster_ld16s(input + j * 2 + 2);
				expected = a + (int64_t)(b - a) * (t % 48000) / 48000;
			}
			assert(out[2 * i] == expected && out[2 * i + 1] == expected);
		}
	}
	uint32_t st[8];
	assert(!aster_pcm_status(st));
	assert(!memcmp(st, (uint32_t[]){3,257,0,N,N,0,48000,0}, sizeof(st)));
	assert(!aster_pcm_close());
	run_worker();
}

static int starvation(const int16_t *block)
{
	uint32_t st[8];
	assert(!aster_pcm_status(st) && st[5] == 1);
	if (submissions == 1) {
		assert(st[0] == 1 && !st[2] && block[0] == 4 && block[8] == 0);
		assert(aster_pcm_write((uint8_t[]){5,0}, 2) == 2);
	} else if (submissions == 2) {
		assert(st[0] == 1 && st[2] == 1 && !block[0]);
		assert(aster_pcm_write((uint8_t[]){6,0,7,0,8,0}, 6) == 6);
		assert(!aster_pcm_status(st) && st[0] == 2);
		assert(!aster_pcm_finish() && !aster_pcm_finish());
		assert(aster_pcm_write(block, 2) == ASTER_EPIPE);
	} else {
		assert(submissions == 3 && st[0] == 3 && !st[2]);
		assert(block[0] == 5 && block[6] == 8 && !block[8]);
	}
	return 0;
}

static int cancel_and_reopen(const int16_t *block)
{
	if (submissions == 1) {
		assert(block[0] == 9 && !aster_pcm_close());
		assert(!aster_pcm_open(16000, 1, 4096, 4096));
		assert(aster_pcm_write((uint8_t[]){2,0}, 2) == 2);
		assert(!aster_pcm_finish());
		return -EIO; /* Late error from the cancelled stream. */
	}
	assert(submissions == 2 && block[0] == 2 && block[4] == 2 && !block[6]);
	return 0;
}

static int timeout_error(const int16_t *block) { (void)block; return -ETIMEDOUT; }

static void terminal(void)
{
	uint32_t st[8];
	assert(!ui_voice.pcm && !effects[0].playing && !effects[0].stopping);
	assert(!aster_pcm_status(st));
	if (on_submit == timeout_error) {
		assert(st[0] == 5 && (int32_t)st[7] == ASTER_ETIMEDOUT && !drains);
		assert(aster_pcm_finish() == ASTER_ETIMEDOUT);
	} else {
		assert(st[0] == 4 && st[2] == 0 && st[3] == st[4] && st[7] == 0);
		assert(!aster_pcm_finish() && drains == (on_submit != NULL));
		if (on_submit == cancel_and_reopen)
			assert(st[3] == 1 && shutdowns == 2);
	}
	assert(!aster_pcm_close());
}

static int16_t cue[500], ui[100];
static const aster_audio_effect_play_desc_t single = {
	.size = sizeof(single), .version = 1, .pitch_q16 = 65536, .gain_q16 = 65536,
};

static void start_cues(bool loop, bool with_ui)
{
	assert(!aster_pcm_open(48000, 1, 256, 1));
	assert(aster_pcm_write((uint8_t[]){9,0}, 2) == 2);
	aster_audio_effect_play_desc_t d = single;
	if (loop)
		d.flags = ASTER_AUDIO_EFFECT_F_LOOP;
	assert(!aster_plat_audio_effect_play_ex(1, &d));
	if (with_ui)
		assert(!aster_plat_audio_ui_play(ui, 100, 1000, 5));
	assert(!aster_pcm_finish());
}

static int finite_tail(const int16_t *block)
{
	uint32_t st[8];
	assert(!aster_pcm_status(st) && st[0] == ASTER_PCM_DRAINING);
	assert(!st[2] && st[3] == 1 && st[4] == 1 && !st[5]);
	assert(aster_plat_audio_effect_play_ex(1, &single) == -EBUSY);
	assert(aster_plat_audio_ui_play(ui, 100, 1000, 6) == -EAGAIN);
	assert(submissions <= 4);
	for (int i = 0; i < 128; ++i) {
		int frame = (submissions - 1) * 128 + i;
		int v = (frame == 0 ? 9 : 0) + (frame < 300 ? 10 : 0) + (frame < 500 ? 20 : 0);
		assert(block[2 * i] == v && block[2 * i + 1] == v);
	}
	return 0;
}

static int bounded_tail(const int16_t *block)
{
	assert(submissions == 1 && block[0] == (effects_suspended ? 9 : 29));
	return 0;
}

static void cancel_block(void)
{
	assert(audio_lock && !effect_mu && !sess_mu);
	assert(!aster_pcm_close());
	assert(!pcm_stream.samples && !ui_voice.pcm && !effects[0].playing);
	assert(!effects[0].stopping && effects[0].pcm == cue && !effects[0].phase);
}

static int cancel_tail(const int16_t *block)
{
	assert(!finite_tail(block));
	if (submissions == 2)
		cancel_block();
	return 0;
}

static void replace_before_mix(void)
{
	cancel_block();
	assert(!aster_pcm_open(48000, 1, 256, 1));
	assert(aster_pcm_write((uint8_t[]){3,0}, 2) == 2);
	assert(!aster_plat_audio_ui_play(ui, 1, 1000, 0));
	assert(!aster_pcm_finish());
}

static int replacement(const int16_t *block)
{
	assert(shutdowns == 1 && submissions == 1);
	assert(block[0] == 13 && block[2] == 10 && block[4] == 10 && !block[6]);
	return 0;
}

static void mixed_cues(void)
{
	for (int i = 0; i < 500; ++i)
		cue[i] = 20;
	for (int i = 0; i < 100; ++i)
		ui[i] = 10;
	effects[0] = (audio_effect_voice_t){.pcm = cue, .rate = 48000, .frames = 500, .channels = 1};
	start_cues(false, true);
	on_submit = finite_tail;
	on_wait = terminal;
	run_worker();
	assert(ui_voice.off == 100 && effects[0].phase == (500u << 16));
	for (int paused = 0; paused <= 1; ++paused) {
		effects_suspended = paused;
		start_cues(!paused, false);
		on_submit = bounded_tail;
		on_wait = terminal;
		run_worker();
	}
	effects_suspended = false;
	start_cues(false, true);
	on_submit = cancel_tail;
	run_worker();
	start_cues(false, true);
	assert(!audio_effect_stop(&effects[0], 100));
	before_mix = cancel_block;
	run_worker();
	start_cues(false, true);
	before_mix = replace_before_mix;
	on_submit = replacement;
	on_wait = terminal;
	run_worker();
	start_cues(false, true);
	on_submit = timeout_error;
	on_wait = terminal;
	run_worker();
	assert(effects[0].pcm == cue);
}

static void replace_during_prefill(void)
{
	assert(!submissions && !shutdowns && !aster_pcm_close());
	closing = true;
	assert(aster_pcm_open(48000, 1, 256, 1) == ASTER_EBUSY);
	closing = false;
	start_cues(false, true);
	on_submit = finite_tail;
	on_wait = terminal;
}

static int ordinary_output(const int16_t *block)
{
	assert(!pcm_owned && block[0] == 17 && !block[2]);
	return 0;
}

static void handoff(void)
{
	assert(!aster_pcm_open(24000, 2, 257, 200));
	assert(aster_pcm_write((uint8_t[]){1,0,2,0}, 4) == 4);
	on_wait = replace_during_prefill;
	run_worker();
	/* The retained cancellation flag must not suppress non-PCM output. */
	bool started = false;
	void *block;
	assert(!k_mutex_lock(&audio_lock, K_FOREVER));
	assert(!k_mem_slab_alloc(&tx_slab, &block, K_NO_WAIT));
	memset(block, 0, output_block);
	((int16_t *)block)[0] = 17;
	on_submit = ordinary_output;
	assert(!i2s_submit(block, &started) && !started);
	assert(submissions == 1 && !tx_slab);
	i2s_shutdown();
	k_mutex_unlock(&audio_lock);
}

int main(void)
{
	contract();
	uint32_t rates[] = {16000, 24000, 32000, 44100, 48000};
	for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++)
		resampling(rates[i]);
	assert(!aster_pcm_open(48000, 1, 256, 4));
	assert(aster_pcm_write((uint8_t[]){4,0,3,0,2,0,1,0}, 8) == 8);
	on_wait = terminal;
	on_submit = starvation;
	run_worker();
	assert(!aster_pcm_open(48000, 1, 256, 1));
	assert(aster_pcm_write((uint8_t[]){9,0}, 2) == 2);
	on_wait = terminal;
	on_submit = cancel_and_reopen;
	run_worker();
	mixed_cues();
	assert(!aster_pcm_open(48000, 1, 256, 1));
	assert(aster_pcm_write((uint8_t[]){9,0}, 2) == 2);
	on_wait = terminal;
	on_submit = timeout_error;
	run_worker();
	assert(!aster_pcm_open(48000, 1, 256, 1) && !aster_pcm_finish());
	on_wait = terminal;
	run_worker();
	handoff();
	return 0;
}
