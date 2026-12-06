"""Check the shared launcher geometry without requiring a board or LVGL."""

import unittest

from test_waveshare import ROOT, run_c


class LauncherResponsiveLayout(unittest.TestCase):
    def test_action_targets_and_drag_regions_do_not_overlap(self):
        layout = ROOT / "systems/zephyr/ui/ui_layout.h"
        run_c(f'#include <assert.h>\n#include "{layout.as_posix()}"\n' + r'''
static int overlap(aster_ui_rect_t a, aster_ui_rect_t b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

int main(void)
{
    const int sizes[][2] = {{240, 320}, {272, 320}, {320, 240}, {320, 320}, {460, 460}, {480, 480},
                            {1024, 768}, {768, 1024}};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        const int w = sizes[i][0], h = sizes[i][1];
        const int status = aster_ui_launcher_status_height(w, h);
        const aster_ui_metrics_t m = aster_ui_metrics(w, h);
        const aster_ui_launcher_home_t home = aster_ui_launcher_home(w, h, status, m.body_font + 8);
        assert(m.tap >= 44 && m.content_w + 2 * m.margin <= w);
        const aster_ui_rect_t boxes[] = {home.stage, home.caption, home.launch, home.previous, home.next};
        for (unsigned j = 0; j < sizeof(boxes) / sizeof(boxes[0]); j++) {
            const aster_ui_rect_t box = boxes[j];
            assert(box.w > 0 && box.h > 0 && box.x >= 0 && box.y >= 0);
            assert(box.x + box.w <= w && box.y + box.h + home.status_h <= h);
            assert(aster_ui_contains(box, box.x + box.w - 1, box.y + box.h - 1));
            assert(!aster_ui_contains(box, box.x + box.w, box.y));
            for (unsigned k = 0; k < j; k++)
                assert(!overlap(box, boxes[k]));
        }
        assert(home.launch.h >= 44);
        assert(home.previous.h == home.launch.h && home.next.h == home.launch.h);
        assert(aster_ui_contains(home.launch, home.track.x, home.track.y));
        assert(aster_ui_contains(home.launch, home.track.x + home.track.w - 1,
                                 home.track.y + home.track.h - 1));
        if (w < 320 && h == 320) {
            assert(home.narrow_portrait);
            assert(home.status_h == 20 && home.status_h + home.stage.y == 52);
            assert(home.status_h + home.launch.y == 274);
            assert(home.track.x == 32 && home.track.w == w - 64 && home.track.h == 32);
            assert(home.previous.y == home.launch.y);
            assert(home.next.y == home.previous.y);
            assert(home.status_h + home.previous.y + home.previous.h == 318);
            assert(home.previous.x + home.previous.w == home.track.x);
            assert(home.next.x == home.track.x + home.track.w);
        } else {
            assert(!home.narrow_portrait);
            assert(home.status_h == status);
            assert(home.stage.y == home.launch.h + m.gap + (home.compact ? 0 : m.gap / 2));
            assert(home.previous.x == m.margin);
            assert(home.previous.w == home.launch.h && home.next.w == home.launch.h);
            assert(home.track.y == home.launch.y && home.track.h == home.launch.h);
        }
        if (h <= 320)
            assert(home.compact && home.previous.y == home.launch.y);
        else
            assert(!home.compact && home.caption.x == home.launch.x &&
                   home.caption.w == home.launch.w);
        aster_ui_rect_t left = aster_ui_action_pair(m.content_w, m.gap, m.tap, false);
        aster_ui_rect_t right = aster_ui_action_pair(m.content_w, m.gap, m.tap, true);
        assert(right.x - left.w == m.gap && right.x + right.w == m.content_w);
        assert(!overlap(left, right));
    }
    assert(aster_ui_metrics(1024, 768).tap == 88);
    assert(aster_ui_metrics(480, 480).tap == 59);
    return 0;
}
''')
