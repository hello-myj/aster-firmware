"""Exercise panel geometry, saturated captures, and settings recovery."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
FIXTURE = r"""
#include "aster_touch_cal.h"
#include "aster_services.h"
#include "aster_os.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool truncate_record;
static const char *board = "calibration-test";

int aster_service_system_info(aster_system_info_t *info)
{
    snprintf(info->board, sizeof(info->board), "%s", board);
    return 0;
}

int aster_os_mutex_create(aster_os_mutex_t *mutex) { (void)mutex; return 0; }
int aster_os_mutex_lock(aster_os_mutex_t *mutex, uint32_t timeout)
{ (void)mutex; (void)timeout; return 0; }
int aster_os_mutex_unlock(aster_os_mutex_t *mutex) { (void)mutex; return 0; }

int aster_service_kv_get(const char *owner, const char *key, void *data, size_t cap, size_t *n)
{
    assert(strcmp(owner, "aster.touch") == 0);
    FILE *f = fopen(key, "rb");
    if (!f)
        return -1;
    *n = fread(data, 1, cap, f);
    if (fgetc(f) != EOF)
        ++*n;
    fclose(f);
    return 0;
}

int aster_service_kv_set(const char *owner, const char *key, const void *data, size_t n)
{
    assert(strcmp(owner, "aster.touch") == 0);
    FILE *f = fopen(key, "wb");
    assert(f);
    if (truncate_record)
        n /= 2;
    assert(fwrite(data, 1, n, f) == n);
    return fclose(f);
}

static aster_cal_profile_t fit(uint16_t w, uint16_t h)
{
    aster_cal_point_t samples[ASTER_CAL_POINTS];
    for (unsigned i = 0; i < ASTER_CAL_POINTS; ++i) {
        samples[i] = aster_cal_target(w, h, i);
        assert(samples[i].x < w && samples[i].y < h);
        switch (i / 6) {
        case ASTER_CAL_LEFT: samples[i].x -= 4; break;
        case ASTER_CAL_RIGHT: samples[i].x += 6 + i % 3; break;
        case ASTER_CAL_TOP: samples[i].y -= 4; break;
        case ASTER_CAL_BOTTOM: samples[i].y += 7; break;
        }
    }
    aster_cal_profile_t profile;
    assert(aster_cal_fit(&profile, w, h, samples, 0xffffff) >= 12);
    assert(aster_cal_valid(&profile));
    for (unsigned i = 0; i < ASTER_CAL_POINTS; ++i) {
        aster_cal_point_t p = aster_cal_apply(&profile, samples[i]);
        aster_cal_point_t raw = aster_cal_invert(&profile, p);
        p = aster_cal_apply(&profile, raw);
        aster_cal_point_t expected = aster_cal_target(w, h, i);
        if (i / 6 < ASTER_CAL_TOP)
            assert(p.x <= expected.x + 3 && p.x + 3 >= expected.x);
        else
            assert(p.y <= expected.y + 3 && p.y + 3 >= expected.y);
    }
    for (unsigned y = 0; y < h; y += 17) {
        unsigned last = 0;
        for (unsigned x = 0; x < w; ++x) {
            const aster_cal_point_t p = aster_cal_apply(&profile, (aster_cal_point_t){x,y});
            assert(p.x >= last && p.x - last <= 4 && p.x < w && p.y < h);
            last = p.x;
        }
        assert(last == w - 1u);
    }
    /* Saturated outer samples leave the inner lane anchor useful. */
    const unsigned index = ASTER_CAL_RIGHT * 6;
    samples[index].x = w - 1;
    aster_cal_profile_t partial;
    assert(aster_cal_fit(&partial, w, h, samples, 0xffffff));
    assert(aster_cal_valid(&partial));
    assert(partial.side[ASTER_CAL_RIGHT][0].count == 1);
    assert(aster_cal_apply(&partial, (aster_cal_point_t){w-1,h/4}).x == w-1);
    return profile;
}
"""

HARNESS = FIXTURE + r"""
int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!strcmp(argv[1], "math")) {
        fit(240,320);
        fit(320,480);
        fit(460,460);
        fit(480,480);
        return 0;
    }
    if (!strcmp(argv[1], "other-board"))
        board = "another-device";
    aster_touch_cal_load();
    if (!strcmp(argv[1], "empty") || !strcmp(argv[1], "other-board")) {
        assert(!aster_touch_cal_enabled());
        return 0;
    }
    if (!strcmp(argv[1], "save")) {
        aster_cal_profile_t profile = fit(480,480);
        assert(!aster_touch_cal_save(&profile));
        return 0;
    }
    assert(aster_touch_cal_enabled());
    if (!strcmp(argv[1], "truncate")) {
        truncate_record = true;
        assert(aster_touch_cal_reset() < 0);
        assert(aster_touch_cal_enabled());
    }
    if (!strcmp(argv[1], "reset"))
        return aster_touch_cal_reset();
    uint32_t x = 452, y = 240;
    aster_touch_cal_sampling(true);
    aster_touch_cal_map(480,480,&x,&y,false);
    assert(x == 452 && y == 240);
    aster_touch_cal_sampling(false);
    aster_touch_cal_map(460,460,&x,&y,false);
    assert(x == 452);
    aster_touch_cal_map(480,480,&x,&y,false);
    assert(x < 452);
    return 0;
}
"""


@unittest.skipUnless(shutil.which("cc"), "requires a host C compiler")
class TouchCalibrationTests(unittest.TestCase):
    def test_s3_calibrates_in_portrait_before_rotation(self):
        # Exercise the display port's real forward and inverse paths without a panel.
        display = (ROOT / "platform/esp32s3/display.c").read_text()
        mapping = display[display.index("static void panel_to_logical("):
                          display.index("int aster_plat_display_rotation_set(")]
        fixture = FIXTURE + r"""
#define CONFIG_ASTER_TOUCH_CALIBRATION 1
#define IS_ENABLED(x) (x)
#define LOG_WRN(...) ((void)0)
static int disp_dev = 1, s_rot;
static void panel_geom(uint32_t *w, uint32_t *h)
{
    *w = CONFIG_ASTER_AXS15231B_TOUCH ? 320 : 240;
    *h = CONFIG_ASTER_AXS15231B_TOUCH ? 480 : 320;
}
""" + mapping + r"""
int main(void)
{
    uint32_t w, h;
    panel_geom(&w, &h);
    aster_touch_cal_load();
    aster_cal_profile_t profile = fit(w, h);
    assert(!aster_touch_cal_save(&profile));
    const aster_cal_point_t raw = {w - 13, h / 2};
    const aster_cal_point_t p = aster_cal_apply(&profile, raw);
    assert(p.x < raw.x);
    const uint32_t expected[][2] = {
        {p.x, p.y}, {h - 1 - p.y, p.x},
        {w - 1 - p.x, h - 1 - p.y}, {p.y, w - 1 - p.x}
    };
    for (s_rot = 0; s_rot < 360; s_rot += 90) {
        uint32_t x = CONFIG_ASTER_AXS15231B_TOUCH ? raw.x : raw.y;
        uint32_t y = CONFIG_ASTER_AXS15231B_TOUCH ? raw.y : raw.x;
        aster_plat_display_touch_map(&x, &y);
        assert(x == expected[s_rot / 90][0] && y == expected[s_rot / 90][1]);
        aster_plat_display_touch_unmap(&x, &y);
        aster_plat_display_touch_map(&x, &y);
        assert(x == expected[s_rot / 90][0] && y == expected[s_rot / 90][1]);
    }
    return 0;
}
"""
        for axs in (0, 1):
            with self.subTest(axs=axs), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                exe = self.build_fixture(root, fixture, f"-DCONFIG_ASTER_AXS15231B_TOUCH={axs}")
                subprocess.run([str(exe)], cwd=root, check=True)

    @staticmethod
    def build_fixture(root, source, *flags):
        src = root / "fixture.c"
        src.write_text(source, encoding="utf-8")
        exe = root / "fixture"
        port = ROOT / "common/port"
        subprocess.run([
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", *flags, "-I", str(port),
            "-I", str(ROOT / "contract/include"), str(src),
            str(port / "aster_touch_cal_math.c"), str(port / "aster_touch_cal.c"),
            "-o", str(exe),
        ], check=True)
        return exe

    def test_supported_geometries_and_persistence(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            exe = self.build_fixture(root, HARNESS)
            for stage in ("math", "empty", "save", "load", "other-board",
                          "truncate", "load", "reset", "empty"):
                with self.subTest(stage=stage):
                    subprocess.run([str(exe), stage], cwd=root, check=True)
