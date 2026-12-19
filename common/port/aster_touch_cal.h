/* SPDX-License-Identifier: MIT */
#ifndef ASTER_TOUCH_CAL_H
#define ASTER_TOUCH_CAL_H

#include <stdbool.h>
#include <stdint.h>

enum { ASTER_CAL_SIDES = 4, ASTER_CAL_LANES = 3, ASTER_CAL_POINTS = 24 };
enum { ASTER_CAL_LEFT, ASTER_CAL_RIGHT, ASTER_CAL_TOP, ASTER_CAL_BOTTOM };

typedef struct { uint16_t x, y; } aster_cal_point_t;
typedef struct { uint16_t raw, screen; } aster_cal_knot_t;
typedef struct {
    aster_cal_knot_t point[2];
    uint16_t count, reserved;
} aster_cal_curve_t;
typedef struct {
    uint16_t width, height;
    aster_cal_curve_t side[ASTER_CAL_SIDES][ASTER_CAL_LANES];
} aster_cal_profile_t;

aster_cal_point_t aster_cal_target(uint16_t width, uint16_t height, unsigned index);
unsigned aster_cal_fit(aster_cal_profile_t *out, uint16_t width, uint16_t height,
                      const aster_cal_point_t samples[ASTER_CAL_POINTS], uint32_t valid);
bool aster_cal_valid(const aster_cal_profile_t *profile);
aster_cal_point_t aster_cal_apply(const aster_cal_profile_t *profile, aster_cal_point_t raw);
aster_cal_point_t aster_cal_invert(const aster_cal_profile_t *profile, aster_cal_point_t screen);

/* Per-device settings and the live touch path. The wizard bypasses the saved
 * profile while collecting raw panel coordinates and comparing candidates. */
void aster_touch_cal_load(void);
int aster_touch_cal_save(const aster_cal_profile_t *profile);
int aster_touch_cal_reset(void);
bool aster_touch_cal_enabled(void);
bool aster_touch_cal_current(aster_cal_profile_t *profile);
void aster_touch_cal_sampling(bool enabled);
bool aster_touch_cal_active(void);
void aster_touch_cal_map(uint32_t width, uint32_t height, uint32_t *x, uint32_t *y, bool inverse);

#endif
