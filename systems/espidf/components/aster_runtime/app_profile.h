/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#if defined(ESP_PLATFORM) && !defined(ASTER_IDF_HOST_TEST)
#include "sdkconfig.h"
#endif

#if CONFIG_ASTER_APP_PROFILE
void app_profile_begin(void);
void app_profile_sample(void);
void app_profile_end(int result);
void app_profile_frame(uint64_t us, uint32_t fps);
void app_profile_present(uint64_t begin);
void app_profile_pcm(void);
#endif
