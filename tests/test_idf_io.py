"""Exercise the IDF display and input registration boundary without a board."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'systems/espidf/components/aster_runtime'


class IdfIo(unittest.TestCase):
    def test_panel_limits_do_not_erase_independent_callbacks(self):
        # The system UI helpers are normally compiled under ESP_PLATFORM.
        gfx = (RUNTIME / 'graphics.c').read_text()
        helpers = gfx[gfx.index('int aster_plat_display_get_info('):
                      gfx.index('void aster_plat_display_flush_drain(')]
        # Reuse the scaler fixture's WAMR memory stubs with the real graphics.c.
        program = r"""
#define CONFIG_ASTER_BOARD_OSPTEK_P4 0
#define main scale_fit_main
#include "scale_fit_host.c"
#undef main
static unsigned calls;
static uint8_t pixel[2];
static const uint8_t *capture(void) { calls++; return pixel; }
static void perf(void) { calls++; }
static int light(bool on, uint8_t level) { (void)on; (void)level; calls++; return 0; }
static int panel(const uint8_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pitch)
{
    (void)p; (void)x; (void)y; (void)w; (void)h; (void)pitch;
    calls++;
    return 0;
}
static int single(uint32_t *x, uint32_t *y) { *x = *y = 0; calls++; return 1; }
static int multi(aster_idf_touch_point_t *points) { (void)points; calls++; return 3; }
static int imu(float *ax, float *ay, float *az, float *gx, float *gy, float *gz)
{
    *ax = *ay = *az = *gx = *gy = *gz = 42;
    return 0;
}

int main(void)
{
    const aster_system_info_t identity = {.board = "test-board", .cpu_arch = ASTER_ARCH_RISCV};
    const aster_idf_io_t good = {
        .width = 480, .height = 480, .present = panel, .touch = single, .touch_frame = multi,
        .max_touch_points = 2, .backlight = light, .imu_read = imu, .system_info = &identity,
        .display_perf_reset = perf, .display_perf_report = perf
    };
    aster_system_info_t info;
    aster_display_info_t display;
    aster_event_t event;
    float v[6];
    const unsigned sizes[][2] = {{0, 480}, {480, 0}, {481, 480}, {480, 481}, {480, 480}};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(sizes[0]); i++) {
        aster_idf_set_io(&good);
        assert(!aster_idf_capture());
        aster_idf_set_capture(capture);
        assert(aster_idf_capture() == pixel && aster_idf_display_count() == 1);
        assert(aster_idf_touch_capacity() == 2 && aster_idf_touch_event(&event));
        assert(aster_idf_touch_pending());
        assert(!aster_plat_display_write_at(pixel, 479, 479, 1, 1, 1));
        assert(aster_plat_display_write_at(pixel, 480, 479, 1, 1, 1) == ASTER_EINVAL);
        aster_idf_io_t bad = good;
        bad.width = sizes[i][0];
        bad.height = sizes[i][1];
        if (bad.width == 480 && bad.height == 480) bad.present = NULL;
        calls = 0;
        aster_idf_set_io(&bad);
        assert(!aster_idf_display_count() && !aster_idf_feature(ASTER_FEATURE_DISPLAY));
        assert(!aster_idf_feature(ASTER_FEATURE_FRAMEBUFFER) && !aster_idf_feature(ASTER_FEATURE_TOUCH));
        assert(!aster_idf_touch_capacity() && !aster_idf_touch_mask() && !aster_idf_touch_pending());
        assert(!aster_idf_touch_event(&event));
        assert(display_info(NULL, 0, 256, sizeof(display)) == ASTER_ENODEV);
        assert(create(NULL, 0, 0, 0) == ASTER_ENODEV);
        assert(aster_plat_display_get_info(0, &display) == ASTER_ENODEV);
        assert(aster_plat_display_write_at(pixel, 0, 0, 1, 1, 1) == ASTER_ENODEV);
        assert(aster_plat_display_clear(0) == ASTER_ENODEV);
        assert(aster_idf_board_backlight(true, 1) == ASTER_ENOTSUP);
        assert(!aster_idf_capture());
        aster_idf_set_capture(capture);
        aster_idf_graphics_perf_reset();
        aster_idf_graphics_perf_report();
        assert(!aster_idf_capture() && !calls);
        aster_idf_system_info(&info);
        assert(!strcmp(info.board, identity.board) && info.cpu_arch == identity.cpu_arch);
        assert(aster_idf_feature(ASTER_FEATURE_ACCELEROMETER) && aster_idf_feature(ASTER_FEATURE_GYROSCOPE));
        assert(!aster_idf_imu_read(v, v+1, v+2, v+3, v+4, v+5) && v[5] == 42);
    }
    aster_idf_io_t fallback = good;
    fallback.max_touch_points = ASTER_IDF_MAX_TOUCH + 1;
    fallback.imu_read = NULL;
    aster_idf_set_io(&fallback);
    assert(aster_idf_touch_capacity() == 1 && aster_idf_touch_event(&event));
    assert(!aster_idf_feature(ASTER_FEATURE_ACCELEROMETER) && !aster_idf_feature(ASTER_FEATURE_GYROSCOPE));
    assert(aster_idf_imu_read(v, v+1, v+2, v+3, v+4, v+5) == ASTER_ENODEV);
    aster_idf_set_io(NULL);
    aster_idf_system_info(&info);
    assert(!info.board[0] && !aster_idf_feature(ASTER_FEATURE_TOUCH));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'io'
            (Path(tmp) / 'display_write.inc').write_text(helpers)
            includes = [Path(tmp), ROOT / 'tests', RUNTIME, ROOT / 'contract/include', ROOT / 'common/package',
                        ROOT / 'modules/wamr/core/iwasm/include']
            subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-no-pie',
                            *['-I' + str(p) for p in includes], '-x', 'c', '-', '-o', exe],
                           input=program, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)
