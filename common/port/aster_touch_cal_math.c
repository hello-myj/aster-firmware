/* SPDX-License-Identifier: MIT */
#include "aster_touch_cal.h"
#include <string.h>

enum { MAX_GAIN = 4, MIN_SIZE = 160, MAX_SIZE = 2048 };
static int maximum(int x, int y) { return x > y ? x : y; }
static int minimum(int x, int y) { return x < y ? x : y; }
static int magnitude(int x) { return x < 0 ? -x : x; }

static bool dimensions(uint16_t w, uint16_t h)
{
    return w >= MIN_SIZE && h >= MIN_SIZE && w <= MAX_SIZE && h <= MAX_SIZE;
}

aster_cal_point_t aster_cal_target(uint16_t width, uint16_t height, unsigned index)
{
    if (!dimensions(width, height) || index >= ASTER_CAL_POINTS)
        return (aster_cal_point_t){0};
    const unsigned side = index / 6, lane = index / 2 % 3;
    const bool horizontal = side < ASTER_CAL_TOP;
    const unsigned along = horizontal ? width : height;
    const unsigned across = horizontal ? height : width;
    const unsigned margin = (index & 1) ? along / 9 : along / 15;
    const unsigned coordinate = (side & 1) ? along - 1 - margin : margin;
    const unsigned row = across * (lane + 1) / 4;
    return horizontal ? (aster_cal_point_t){coordinate, row} :
                        (aster_cal_point_t){row, coordinate};
}

static void bounds(unsigned side, unsigned limit, int *first, int *last)
{
    *first = (side & 1) ? (int)limit / 2 : 0;
    *last = (side & 1) ? (int)limit - 1 : (int)limit / 2;
}

static bool bounded_segment(int raw, int screen, int prev_raw, int prev_screen)
{
    return raw > prev_raw && screen >= prev_screen &&
           screen - prev_screen <= MAX_GAIN * (raw - prev_raw);
}

bool aster_cal_valid(const aster_cal_profile_t *profile)
{
    if (!profile || !dimensions(profile->width, profile->height))
        return false;
    for (unsigned side = 0; side < ASTER_CAL_SIDES; ++side) {
        int first, last;
        bounds(side, side < ASTER_CAL_TOP ? profile->width : profile->height, &first, &last);
        for (unsigned lane = 0; lane < ASTER_CAL_LANES; ++lane) {
            const aster_cal_curve_t *curve = &profile->side[side][lane];
            if (curve->count > 2 || curve->reserved)
                return false;
            int prev_raw = first, prev_screen = first;
            for (unsigned i = 0; i < curve->count; ++i) {
                const aster_cal_knot_t p = curve->point[i];
                if (p.raw >= last || p.screen > last ||
                    !bounded_segment(p.raw, p.screen, prev_raw, prev_screen))
                    return false;
                prev_raw = p.raw;
                prev_screen = p.screen;
            }
            if (!bounded_segment(last, last, prev_raw, prev_screen))
                return false;
        }
    }
    return true;
}

unsigned aster_cal_fit(aster_cal_profile_t *out, uint16_t width, uint16_t height,
                      const aster_cal_point_t samples[ASTER_CAL_POINTS], uint32_t valid)
{
    memset(out, 0, sizeof(*out));
    if (!dimensions(width, height))
        return 0;
    out->width = width;
    out->height = height;
    unsigned calibrated = 0;
    for (unsigned side = 0; side < ASTER_CAL_SIDES; ++side) {
        const bool horizontal = side < ASTER_CAL_TOP;
        int first, last;
        bounds(side, horizontal ? width : height, &first, &last);
        for (unsigned lane = 0; lane < ASTER_CAL_LANES; ++lane) {
            aster_cal_curve_t *curve = &out->side[side][lane];
            const unsigned start = side * 6 + lane * 2;
            int prev_raw = first, prev_screen = first;
            for (unsigned i = 0; i < 2; ++i) {
                const unsigned idx = start + ((side & 1) ? 1 - i : i);
                if (!(valid & (1u << idx)))
                    continue;
                const aster_cal_point_t target = aster_cal_target(width, height, idx);
                const int raw = horizontal ? samples[idx].x : samples[idx].y;
                const int screen = horizontal ? target.x : target.y;
                const int cross_error = horizontal ? (int)samples[idx].y - target.y :
                                                     (int)samples[idx].x - target.x;
                const int across = horizontal ? height : width;
                /* A saturated edge or a badly misplaced tap cannot anchor
                 * the curve; the other in-range anchor can still be useful. */
                if (raw <= prev_raw || raw >= last ||
                    magnitude(cross_error) > across / 10 ||
                    magnitude(raw - screen) > (last - first) / 3)
                    continue;
                const int low = maximum(prev_screen, last - MAX_GAIN * (last - raw));
                const int high = minimum(last, prev_screen + MAX_GAIN * (raw - prev_raw));
                const int mapped = minimum(high, maximum(low, screen));
                curve->point[curve->count++] = (aster_cal_knot_t){raw, mapped};
                calibrated += mapped != raw;
                prev_raw = raw;
                prev_screen = mapped;
            }
        }
    }
    return calibrated;
}

static int interpolate(int pos, int lo, int hi, int before, int after)
{
    const int span = hi - lo;
    /* Inputs and endpoints are positive. Weighted terms avoid negative
     * division and keep decreasing curves rounded the same way. */
    return ((hi - pos) * before + (pos - lo) * after + span / 2) / span;
}

static int curve_apply(const aster_cal_curve_t *curve, int input, int first, int last)
{
    int px = first, py = first;
    for (unsigned i = 0; i < curve->count; ++i) {
        const aster_cal_knot_t point = curve->point[i];
        if (input <= point.raw)
            return interpolate(input, px, point.raw, py, point.screen);
        px = point.raw;
        py = point.screen;
    }
    return interpolate(input, px, last, py, last);
}

static int axis_apply(const aster_cal_profile_t *profile, unsigned side, int input, int across)
{
    const bool horizontal = side < ASTER_CAL_TOP;
    const int span = horizontal ? profile->height : profile->width;
    int first, last;
    bounds(side, horizontal ? profile->width : profile->height, &first, &last);
    if (input <= first || input >= last)
        return input;
    const aster_cal_curve_t *lanes = profile->side[side];
    const int quarter = span / 4, three_quarters = span * 3 / 4;
    if (across <= quarter)
        return curve_apply(&lanes[0], input, first, last);
    if (across >= three_quarters)
        return curve_apply(&lanes[2], input, first, last);
    const int lane = across < span / 2 ? 0 : 1;
    return interpolate(across, span * (lane + 1) / 4, span * (lane + 2) / 4,
        curve_apply(&lanes[lane], input, first, last),
        curve_apply(&lanes[lane + 1], input, first, last));
}

aster_cal_point_t aster_cal_apply(const aster_cal_profile_t *profile, aster_cal_point_t raw)
{
    if (raw.x >= profile->width || raw.y >= profile->height)
        return raw;
    const unsigned xside = raw.x < profile->width / 2 ? ASTER_CAL_LEFT : ASTER_CAL_RIGHT;
    const unsigned yside = raw.y < profile->height / 2 ? ASTER_CAL_TOP : ASTER_CAL_BOTTOM;
    return (aster_cal_point_t){axis_apply(profile, xside, raw.x, raw.y),
                               axis_apply(profile, yside, raw.y, raw.x)};
}

/* Test injection takes a logical target. Search for the closest raw point on
 * each monotonic axis, holding the other axis fixed, then refine the pair. */
static int inverse_axis(const aster_cal_profile_t *profile, unsigned side, int target, int across)
{
    int lo, hi;
    bounds(side, side < ASTER_CAL_TOP ? profile->width : profile->height, &lo, &hi);
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (axis_apply(profile, side, mid, across) < target)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo > 0 && magnitude(axis_apply(profile, side, lo - 1, across) - target) <
                  magnitude(axis_apply(profile, side, lo, across) - target))
        --lo;
    return lo;
}

aster_cal_point_t aster_cal_invert(const aster_cal_profile_t *profile, aster_cal_point_t screen)
{
    if (screen.x >= profile->width || screen.y >= profile->height)
        return screen;
    aster_cal_point_t raw = screen;
    const unsigned xside = screen.x < profile->width / 2 ? ASTER_CAL_LEFT : ASTER_CAL_RIGHT;
    const unsigned yside = screen.y < profile->height / 2 ? ASTER_CAL_TOP : ASTER_CAL_BOTTOM;
    for (unsigned i = 0; i < 3; ++i) {
        raw.x = inverse_axis(profile, xside, screen.x, raw.y);
        raw.y = inverse_axis(profile, yside, screen.y, raw.x);
    }
    return raw;
}
