"""Fault-inject real IDF quick-panel restore, app presents, and UI teardown."""
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_exit_confirm import function
from test_waveshare import ROOT


class PanelRestore(unittest.TestCase):
    def test_owned_retry_keeps_newer_pixels_and_never_crosses_apps(self):
        components = ROOT / 'systems/espidf/components'
        runtime = components / 'aster_runtime'
        gfx = (runtime / 'graphics.c').read_text()
        ui = (components / 'aster_ui/ui.c').read_text()
        platform = (components / 'aster_ui/platform.c').read_text()
        panel = (ROOT / 'systems/zephyr/ui/qpanel.c').read_text()
        start = gfx.index('static const uint8_t *(*capture_callback)')
        drawing = gfx[start:gfx.index('static aster_frame_state_t frame;', start)]
        drawing = drawing[:drawing.rindex('#ifdef ESP_PLATFORM')]
        program = (STUBS + drawing + function(gfx, 'aster_idf_set_io') +
                   function(gfx, 'aster_plat_display_get_info') +
                   function(gfx, 'aster_plat_display_write_at') +
                   function(gfx, 'aster_idf_present_ui') +
                   function(platform, 'aster_plat_display_write_at_ex') +
                   ''.join(function(panel, name) for name in (
                       'snapshot_take', 'glass_put_back', 'aster_qpanel_close',
                       'aster_qpanel_force_close', 'aster_qpanel_on_app_stop')) +
                   function(ui, 'app_tick') + function(ui, 'aster_idf_ui_after_app') + CASES)
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder) / 'restore'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-no-pie',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-I' + str(runtime), '-I' + str(ROOT / 'contract/include'),
                            '-I' + str(ROOT / 'common/package'), '-x', 'c', '-', '-o', str(out)],
                           input=program, text=True, check=True)
            subprocess.run([out], check=True, timeout=5)


STUBS = r'''
#define ESP_PLATFORM 1
#define ASTER_IDF_HOST_TEST 1
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <aster/display.h>
#include <aster/error.h>
#include "aster_idf_runtime.h"
enum { W=4, H=3, N=W*H };
static aster_idf_io_t io;
static uint16_t visible[N], wanted[N];
static int64_t now;
static unsigned allocs, frees, attempts, writes, pumps, exits;
static bool fail_alloc, reject, frozen, app_active=true;
static atomic_int perf_request = -1;
static unsigned font_sessions = 1;
static void aster_font_sd_session_end(void) { if (font_sessions) --font_sessions; }
static int64_t esp_timer_get_time(void) { return now; }
static void *aster_psram_alloc(size_t size) {
    if (fail_alloc) return NULL;
    assert(size==sizeof(visible)); ++allocs; return malloc(size);
}
static void aster_psram_free(void *ptr) { assert(ptr); ++frees; free(ptr); }
bool aster_idf_app_glass_frozen(void) { return frozen; }
static const uint8_t *capture(void) {
    return reject ? NULL : (const uint8_t *)visible;
}
static int lcd_ui(const uint8_t *p,uint32_t y,uint32_t h,bool last) {
    assert(!y && h==H && last && p!=(const uint8_t *)visible);
    ++attempts;
    if (reject) return -1;
    memcpy(visible,p,sizeof(visible));
    return 0;
}
static int lcd_direct(const uint8_t *p,uint32_t x,uint32_t y,uint32_t w,uint32_t h,uint32_t pitch) {
    assert(!reject);
    ++writes;
    for (uint32_t row=0;row<h;row++)
        memcpy(visible+(y+row)*W+x,p+(size_t)row*pitch*2,w*2);
    return 0;
}
static void aster_idf_graphics_reset_touch(void) {}
static void aster_ui_fonts_advance(void) {}
static void aster_qpanel_tick(void) { ++pumps; }
static bool aster_qpanel_is_open(void) { return frozen; }
static void aster_ui_lvgl_pump(void) {}
static bool aster_qpanel_take_exit_confirmed(void) { return false; }
void aster_idf_exit_current(int code) { assert(code==0); ++exits; }
#define s_frozen frozen
#define aster_service_logf(...) ((void)0)
#define aster_device_display_glass_frame aster_plat_display_glass_frame
#define aster_device_display_write_at_ex aster_plat_display_write_at_ex
static uint8_t *s_snap;
static bool s_exit_confirmed;
static void *s_sheet,*s_scrim;
static unsigned snapshots, releases, drains;
static void *aster_os_alloc_external(size_t bytes) {
    assert(bytes==sizeof(visible)); ++snapshots; return malloc(bytes);
}
static void aster_os_free_external(void *p) {
    assert(!s_sheet && !s_scrim && !frozen && p==s_snap);
    ++releases; free(p);
}
static void aster_device_display_flush_drain(void) { ++drains; }
static unsigned aster_ui_lvgl_layout_width(void) { return W; }
static unsigned aster_ui_lvgl_layout_height(void) { return H; }
static void ui_teardown(void) { s_sheet=s_scrim=NULL; }
static void lv_refr_now(void *unused) { (void)unused; assert(frozen && !s_sheet); }
static void reset_app_touch(void) {}
static void aster_launcher_app_finished(int result) { assert(!result); }
'''

CASES = r'''
static void get_snapshot(uint8_t *saved) {
    const uint8_t *p;
    uint32_t w,h,pitch;
    assert(aster_plat_display_glass_frame(&p,&w,&h,&pitch));
    assert(w==W && h==H && pitch==W);
    memcpy(saved,p,sizeof(visible));
    for (unsigned i=0;i<N;i++)
        assert(saved[2*i]==wanted[i]>>8 && saved[2*i+1]==(wanted[i]&255));
}
static void fail_restore(void) {
    unsigned before=attempts;
    assert(snapshot_take());
    s_sheet=s_scrim=(void*)1;
    memset(visible,0x35,sizeof(visible));
    frozen=reject=fail_alloc=true;
    aster_qpanel_close(true);
    assert(!frozen && attempts==before+1);
    memset(s_snap,0,sizeof(visible)); /* Must no longer be borrowed. */
}
int main(void) {
    aster_idf_io_t display={.width=W,.height=H,.present=lcd_direct,.present_ui=lcd_ui};
    aster_idf_set_io(&display);
    aster_idf_set_capture(capture);
    uint8_t saved[sizeof(visible)];
    for (unsigned i=0;i<N;i++) visible[i]=wanted[i]=0x1200+23*i;
    fail_alloc=true;
    assert(aster_plat_display_write_at_ex(saved,0,0,W,H,W,true)==ASTER_ENOMEM);
    assert(!attempts && !writes);
    fail_alloc=false;
    fail_restore();
    assert(attempts==1 && !writes && allocs==1);
    now=19999; app_tick(); assert(attempts==1);
    reject=false;
    ++now; app_tick(); assert(attempts==2 && !memcmp(visible,wanted,sizeof(wanted)));
    now+=100000; app_tick(); assert(attempts==2);

    fail_restore();
    uint16_t partial[]={0x2143,0x6587,0xaaaa,0x3060,0x90c0};
    assert(!guest_present((uint8_t *)partial,1,0,2,2,3));
    wanted[1]=partial[0]; wanted[2]=partial[1];
    wanted[5]=partial[3]; wanted[6]=partial[4];
    memset(partial,0,sizeof(partial));
    uint16_t decoder=0xfe01;
    assert(!aster_plat_display_write_at((uint8_t *)&decoder,3,2,1,1,1));
    wanted[N-1]=decoder;
    decoder=0;
    assert(!writes && !aster_idf_capture());
    /* Reopening the return dialog while scanout is lost uses the latest
     * private pixels. The pending frame must never replace that dialog. */
    get_snapshot(saved); get_snapshot(saved);
    frozen=true;
    now+=1000000; app_tick(); assert(attempts==3);
    assert(!guest_present((uint8_t *)partial,0,0,1,1,1));
    frozen=false;
    reject=false; app_tick();
    assert(attempts==4 && !memcmp(visible,wanted,sizeof(wanted)));

    fail_restore();
    for (unsigned i=0;i<2000;i++) { now+=1000; app_tick(); }
    assert(pumps>=2000 && attempts>6 && attempts<=16 && !exits && !writes);
    uint16_t full[N];
    for (unsigned i=0;i<N;i++) full[i]=wanted[i]=0x85b0+i;
    assert(!guest_present((uint8_t *)full,0,0,W,H,W));
    memset(full,0,sizeof(full));
    reject=false; now+=320000; app_tick();
    assert(!memcmp(visible,wanted,sizeof(wanted)) && allocs==1);
    assert(!guest_present((uint8_t *)&decoder,1,1,1,1,1));
    wanted[5]=0; assert(writes==1);
    now+=320000; app_tick();
    assert(!memcmp(visible,wanted,sizeof(wanted)));

    fail_restore();
    unsigned before=attempts;
    aster_idf_ui_after_app(0);
    assert(frees==1 && !app_active && !s_snap && snapshots==1 && releases==1);
    assert(!font_sessions && !atomic_load(&perf_request));
    aster_idf_ui_after_app(0);
    assert(frees==1 && releases==1);
    reject=fail_alloc=false; app_active=true; font_sessions=1; atomic_store(&perf_request,-1);
    memset(visible,0xb2,sizeof(visible)); memcpy(wanted,visible,sizeof(wanted));
    now+=320000; app_tick();
    assert(attempts==before && !memcmp(visible,wanted,sizeof(wanted)));
    fail_restore();
    before=attempts;
    aster_idf_set_io(NULL);
    now+=320000; app_tick();
    assert(attempts==before && allocs==frees);
    /* A stop while the second app still has a sheet must never restore. */
    s_scrim=s_sheet=(void*)1;
    frozen=true;
    aster_idf_ui_after_app(0);
    assert(!frozen && !s_snap && attempts==before && snapshots==2 && releases==2);
    assert(!font_sessions && !atomic_load(&perf_request));
    return 0;
}
'''
