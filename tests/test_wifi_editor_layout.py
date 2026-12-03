"""Responsive launcher keyboard and how the network form fits around it."""
import unittest

from test_waveshare import ROOT, run_c


class WifiEditorLayout(unittest.TestCase):
    def test_keyboard_scales_and_keeps_the_active_field_above_it(self):
        header = ROOT / "systems/zephyr/ui/wifi_editor_layout.h"
        run_c(f'#include <assert.h>\n#include "{header.as_posix()}"\n' + r'''
static void check_layout(int width, int height)
{
    const struct wifi_editor_layout g = wifi_editor_geometry(width, height);
    const aster_launcher_keyboard_layout_t k = aster_launcher_keyboard_geometry(width, height);
    assert(g.keyboard.scale == k.scale && g.keyboard.x == k.x && g.keyboard.y == k.y);
    assert(g.keyboard.width == k.width && g.keyboard.height == k.height);
    assert(g.form_x >= k.x && g.form_w > 0);
    assert(g.form_x + g.form_w <= k.x + k.width);
    assert(k.x >= 0 && k.x + k.width <= width);
    assert(k.y >= 0 && k.y + k.height <= height);
    const int field_bottom = g.single_field ? 72 + 36 : 140 + 36;
    assert(aster_launcher_keyboard_px(k.scale, field_bottom) < k.y);
    if (g.show_submit) {
        assert(g.submit_y >= aster_launcher_keyboard_px(k.scale, 208));
        assert(g.submit_y + aster_launcher_keyboard_px(k.scale, 40) < k.y);
    }
}

int main(void)
{
    const int sizes[][2] = {{240, 320}, {320, 240}, {320, 480}, {480, 320},
                            {480, 480}, {1024, 768}, {768, 1024}};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
        check_layout(sizes[i][0], sizes[i][1]);

    const struct wifi_editor_layout compact = wifi_editor_geometry(320, 240);
    assert(compact.single_field && !compact.show_submit && !compact.show_hint);
    assert(compact.keyboard.height == 120 && aster_launcher_keyboard_px(compact.keyboard.scale, 16) == 16);

    const struct wifi_editor_layout f101 = wifi_editor_geometry(1024, 768);
    assert(f101.keyboard.width == 960 && f101.keyboard.height == 240);
    assert((f101.keyboard.height - 3 * aster_launcher_keyboard_px(f101.keyboard.scale, 3)) / 4 >= 44);
    assert(aster_launcher_keyboard_px(f101.keyboard.scale, 16) == 32);
    assert(!f101.single_field && f101.show_hint && f101.show_submit);
    return 0;
}
''')


if __name__ == "__main__":
    unittest.main()
