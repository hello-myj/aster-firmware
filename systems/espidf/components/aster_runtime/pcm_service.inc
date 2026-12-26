/* SPDX-License-Identifier: MIT
 * The single VM owner creates and destroys streams. The audio worker only
 * sees host-owned samples, never a pointer into a suspended guest.
 */
#include "aster_pcm.h"

static uint32_t pcm_serial, pcm_handle;

static void pcm_release(void)
{
    if (pcm_handle) {
#if CONFIG_ASTER_APP_PROFILE
        app_profile_pcm();
#endif
        pcm_handle = 0;
        (void)aster_pcm_close();
    }
}

static int32_t service_pcm(wasm_exec_env_t env, uint32_t op, uint32_t handle,
                           const void *input, uint32_t size, void *output, uint32_t capacity)
{
    if (env != vm_owner || !vm_owner)
        return ASTER_EPERM;
    if (op != ASTER_PCM_CLOSE && !aster_idf_has_permission(ASTER_PERM_PCM))
        return ASTER_EPERM;
    if (op == ASTER_PCM_OPEN) {
        aster_pcm_config_t config;
        if (handle || size != sizeof(config) || capacity != sizeof(pcm_handle))
            return ASTER_EINVAL;
        if (pcm_handle)
            return ASTER_EBUSY;
        if (pcm_serial == INT32_MAX)
            return ASTER_ENOSPC;
        memcpy(&config, input, sizeof(config));
        int result = aster_pcm_open(config.rate, config.channels, config.capacity_frames,
                                    config.prefill_frames);
        if (result)
            return result;
        pcm_handle = ++pcm_serial;
        memcpy(output, &pcm_handle, sizeof(pcm_handle));
        return ASTER_OK;
    }
    if (!handle || handle != pcm_handle)
        return ASTER_EBADF;
    switch (op) {
    case ASTER_PCM_WRITE:
        if (!size || size > 4096 || capacity)
            return ASTER_EINVAL;
        return aster_pcm_write(input, size);
    case ASTER_PCM_STATUS: {
        uint32_t words[8];
        if (size || capacity != sizeof(words))
            return ASTER_EINVAL;
        int result = aster_pcm_status(words);
        if (!result)
            memcpy(output, words, sizeof(words));
        return result;
    }
    case ASTER_PCM_FINISH:
        return size || capacity ? ASTER_EINVAL : aster_pcm_finish();
    case ASTER_PCM_CLOSE: {
        if (size || capacity)
            return ASTER_EINVAL;
#if CONFIG_ASTER_APP_PROFILE
        app_profile_pcm();
#endif
        int result = aster_pcm_close();
        if (!result)
            pcm_handle = 0;
        return result;
    }
    default:
        return ASTER_ENOTSUP;
    }
}
