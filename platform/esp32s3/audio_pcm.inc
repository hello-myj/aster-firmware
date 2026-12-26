/* SPDX-License-Identifier: MIT. Live S16LE source for the shared I2S player. */
#include "aster_pcm.h"
#include "aster_power.h"
#include <aster/services.h>
#include <stdatomic.h>

#define PCM_OUTPUT_RATE 48000u

/* sess_mu protects all ring access. The worker only keeps a private TX
 * block across driver calls. close can therefore free the ring immediately.
 * pcm_owned covers the worker's entire lifetime, including hardware teardown.
 * Only the worker clears cancellation, after the previous output has stopped. */
static struct {
	int16_t *samples;
	size_t head;
	uint32_t rate, channels, capacity, prefill, fraction;
	uint32_t state, queued, accepted, consumed, underruns;
	int error;
} pcm_stream;

static bool pcm_blocks_effects(void)
{
	return pcm_owned && pcm_stream.state != ASTER_PCM_PLAYING;
}

/* Called with sess_mu held. Once draining, new cues cannot start. Keep
 * feeding silence for finite tails only. On cancellation or failure discard
 * all voices before another session can start, retaining the loaded clips. */
static bool pcm_finish_voices_locked(bool drain)
{
	k_mutex_lock(&effect_mu, K_FOREVER);
	if (!drain)
		ui_voice.pcm = NULL;
	bool active = ui_voice.pcm != NULL;
	for (int i = 0; i < EFFECT_SLOTS; ++i) {
		audio_effect_voice_t *v = &effects[i];
		if (!v->playing && !v->stopping)
			continue;
		if (drain && v->playing && !effects_suspended &&
		    !(v->desc.flags & ASTER_AUDIO_EFFECT_F_LOOP)) {
			active = true;
		} else {
			v->playing = v->stopping = false;
			v->phase = 0;
		}
	}
	k_mutex_unlock(&effect_mu);
	return active;
}

static int pcm_error(int err)
{
	switch (err) {
	case 0: return ASTER_OK;
	case -ENOMEM: return ASTER_ENOMEM;
	case -ENODEV: return ASTER_ENODEV;
	case -EBUSY: return ASTER_EBUSY;
	case -ETIMEDOUT: return ASTER_ETIMEDOUT;
	default: return ASTER_EIO;
	}
}

static int pcm_reserve_locked(void)
{
	if (pcm_owned) /* Reuse the worker still retiring a cancelled stream. */
		return aster_power_activity_closing() ? ASTER_EBUSY : ASTER_OK;
	/* A synchronous record, beep or play may hold audio_lock without a session. */
	if (k_mutex_lock(&audio_lock, K_NO_WAIT))
		return ASTER_EBUSY;
	int err = aster_power_activity_begin();
	if (!err)
		pcm_owned = true;
	k_mutex_unlock(&audio_lock);
	if (err)
		return pcm_error(err);
	err = wake_player();
	if (err) {
		pcm_owned = false;
		aster_power_activity_end();
	}
	return pcm_error(err);
}

int aster_pcm_open(uint32_t rate, uint32_t channels, uint32_t capacity, uint32_t prefill)
{
	if ((rate != 16000 && rate != 24000 && rate != 32000 && rate != 44100 && rate != 48000) ||
	    (channels != 1 && channels != 2) || capacity < 256 || capacity > 4096 ||
	    !prefill || prefill > capacity)
		return ASTER_EINVAL;
	if (k_mutex_lock(&sess_mu, K_MSEC(5)))
		return ASTER_EAGAIN;
	if (pcm_stream.state || capture_owned || media_owned || input_stream.handle ||
	    sess.state != ASTER_AUDIO_IDLE) {
		k_mutex_unlock(&sess_mu);
		return ASTER_EBUSY;
	}
	/* Mirror frame zero at the end for interpolation across wrap. */
	int16_t *samples = aster_psram_alloc((capacity + 1) * sizeof(*samples));
	int rc = samples ? pcm_reserve_locked() : ASTER_ENOMEM;
	if (rc) {
		aster_psram_free(samples);
	} else {
		pcm_stream.samples = samples;
		pcm_stream.rate = rate;
		pcm_stream.channels = channels;
		pcm_stream.capacity = capacity;
		pcm_stream.prefill = prefill;
		pcm_stream.state = ASTER_PCM_PREFILL;
	}
	k_mutex_unlock(&sess_mu);
	return rc;
}

int aster_pcm_write(const void *data, uint32_t bytes)
{
	if (!data || !bytes)
		return ASTER_EINVAL;
	if (k_mutex_lock(&sess_mu, K_NO_WAIT))
		return ASTER_EAGAIN;
	uint32_t stride = pcm_stream.channels * 2;
	int rc;
	if (!pcm_stream.state)
		rc = ASTER_EBADF;
	else if (bytes % stride)
		rc = ASTER_EINVAL;
	else if (pcm_stream.state >= ASTER_PCM_DRAINING)
		rc = pcm_stream.error ? pcm_stream.error : ASTER_EPIPE;
	else if (pcm_stream.queued == pcm_stream.capacity)
		rc = ASTER_EAGAIN;
	else {
		const uint8_t *p = data;
		uint32_t count = MIN(bytes / stride, pcm_stream.capacity - pcm_stream.queued);
		uint32_t pos = (pcm_stream.head + pcm_stream.queued) % pcm_stream.capacity;
		for (uint32_t i = 0; i < count; i++, p += stride) {
			int32_t sample = aster_ld16s(p);
			if (stride == 4)
				sample = (sample + aster_ld16s(p + 2)) / 2;
			pcm_stream.samples[pos++] = (int16_t)sample;
			if (pos == pcm_stream.capacity)
				pos = 0;
		}
		pcm_stream.samples[pcm_stream.capacity] = pcm_stream.samples[0];
		pcm_stream.queued += count;
		pcm_stream.accepted += count;
		if (pcm_stream.state == ASTER_PCM_PREFILL && pcm_stream.queued >= pcm_stream.prefill) {
			pcm_stream.state = ASTER_PCM_PLAYING;
			k_sem_give(&play_wake);
		}
		rc = (int)(count * stride);
	}
	k_mutex_unlock(&sess_mu);
	return rc;
}

int aster_pcm_status(uint32_t out[8])
{
	if (!out)
		return ASTER_EINVAL;
	k_mutex_lock(&sess_mu, K_FOREVER);
	int rc = pcm_stream.state ? ASTER_OK : ASTER_EBADF;
	if (!rc) {
		out[0] = pcm_stream.state;
		out[1] = pcm_stream.capacity;
		out[2] = pcm_stream.queued;
		out[3] = pcm_stream.accepted;
		out[4] = pcm_stream.consumed;
		out[5] = pcm_stream.underruns;
		out[6] = PCM_OUTPUT_RATE;
		out[7] = (uint32_t)pcm_stream.error;
	}
	k_mutex_unlock(&sess_mu);
	return rc;
}

int aster_pcm_finish(void)
{
	k_mutex_lock(&sess_mu, K_FOREVER);
	int rc = pcm_stream.state ? pcm_stream.error : ASTER_EBADF;
	if (!rc && pcm_stream.state < ASTER_PCM_DRAINING) {
		pcm_stream.state = ASTER_PCM_DRAINING;
		k_sem_give(&play_wake);
	}
	k_mutex_unlock(&sess_mu);
	return rc;
}

int aster_pcm_close(void)
{
	k_mutex_lock(&sess_mu, K_FOREVER);
	int rc = pcm_stream.state ? ASTER_OK : ASTER_EBADF;
	if (!rc) {
		pcm_cancel = true;
		(void)pcm_finish_voices_locked(false);
		aster_psram_free(pcm_stream.samples);
		memset(&pcm_stream, 0, sizeof(pcm_stream));
		k_sem_give(&play_wake);
	}
	k_mutex_unlock(&sess_mu);
	return rc;
}

/* Keep a rational input-frame cursor across both TX and producer boundaries.
 * Count each starvation once and output silence until prefill recovers. */
static void pcm_render_locked(int16_t *dst, size_t frames)
{
	size_t n = 0;
	while (n < frames && pcm_stream.state != ASTER_PCM_PREFILL && pcm_stream.queued) {
		size_t before = pcm_stream.head;
		int16_t sample = audio_rate_sample(pcm_stream.samples + before, MIN(pcm_stream.queued, 2u),
		                                    1, 0, 0, pcm_stream.fraction, PCM_OUTPUT_RATE);
		dst[2 * n] = dst[2 * n + 1] = sample;
		n++;
		audio_rate_advance(&pcm_stream.head, &pcm_stream.fraction, pcm_stream.rate,
		                   PCM_OUTPUT_RATE);
		if (pcm_stream.head != before) {
			if (pcm_stream.head == pcm_stream.capacity)
				pcm_stream.head = 0;
			pcm_stream.queued--;
			pcm_stream.consumed++;
		}
	}
	if (n < frames) {
		memset(dst + 2 * n, 0, (frames - n) * ASTER_PLAT_AUDIO_FRAME);
		if (pcm_stream.state == ASTER_PCM_PLAYING) {
			pcm_stream.underruns++;
			pcm_stream.state = ASTER_PCM_PREFILL;
		}
	}
}

static int pcm_play(void)
{
	k_mutex_lock(&audio_lock, K_FOREVER);
	int err = codecs_init();
	if (!err)
		err = aster_audio_codec.enable(g_vol);
	if (!err)
		err = i2s_setup_rate(I2S_DIR_TX, PCM_OUTPUT_RATE);
	if (!err)
		pa_set(true);
	k_mutex_unlock(&audio_lock);

	bool started = false, drain = false;
	while (!err) {
		void *block;
		k_mutex_lock(&sess_mu, K_FOREVER);
		drain = !pcm_cancel && pcm_stream.state == ASTER_PCM_DRAINING &&
		        !pcm_stream.queued && !pcm_finish_voices_locked(true);
		if (pcm_cancel || drain) {
			k_mutex_unlock(&sess_mu);
			break;
		}
		err = k_mem_slab_alloc(&tx_slab, &block, K_NO_WAIT);
		if (!err)
			pcm_render_locked(block, output_block / ASTER_PLAT_AUDIO_FRAME);
		k_mutex_unlock(&sess_mu);
		if (!err) {
			k_mutex_lock(&audio_lock, K_FOREVER);
			err = i2s_submit(block, &started);
			k_mutex_unlock(&audio_lock);
		}
	}
	k_mutex_lock(&audio_lock, K_FOREVER);
	if (drain && !pcm_cancel) {
		err = i2s_kick(&started, true);
		if (!err && started)
			err = i2s_trigger(i2s_dev, I2S_DIR_TX, I2S_TRIGGER_DRAIN);
	}
	i2s_shutdown();
	pa_set(false);
	k_mutex_unlock(&audio_lock);
	return err;
}

static void pcm_worker(void)
{
	k_mutex_lock(&sess_mu, K_FOREVER);
	while (pcm_stream.state) {
		if (pcm_stream.state == ASTER_PCM_DRAINING && !pcm_stream.queued)
			pcm_stream.state = ASTER_PCM_DRAINED;
		if (pcm_stream.state != ASTER_PCM_PLAYING && pcm_stream.state != ASTER_PCM_DRAINING) {
			k_mutex_unlock(&sess_mu);
			k_sem_take(&play_wake, K_FOREVER);
			k_mutex_lock(&sess_mu, K_FOREVER);
			continue;
		}
		pcm_cancel = false;
		k_mutex_unlock(&sess_mu);
		int err = pcm_play();
		k_mutex_lock(&sess_mu, K_FOREVER);
		if (!pcm_cancel) {
			if (err)
				(void)pcm_finish_voices_locked(false);
			pcm_stream.error = pcm_error(err);
			pcm_stream.state = err ? ASTER_PCM_ERROR : ASTER_PCM_DRAINED;
		}
	}
	pcm_owned = false;
	aster_power_activity_end();
	k_mutex_unlock(&sess_mu);
}
