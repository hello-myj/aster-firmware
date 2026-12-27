"""Exercise actual P4 scanout, private rendering and synchronous app copies."""
import unittest
from test_waveshare import ROOT, run_c

BOARD = ROOT / 'boards/osptek_p4/idf/main'
PAGES = f'#include "{(BOARD / "lcd_pages.h").as_posix()}"\n'


class P4Display(unittest.TestCase):
    def test_borrowed_pixels_are_independent_of_interrupts(self):
        src = (ROOT / 'boards/osptek_p4/idf/main/main.c').read_text()
        self.assertNotIn('esp_lcd_dpi_panel_enable_dma2d(', src)
        self.assertNotIn('on_color_trans_done', src)
        self.assertIn('.on_refresh_done = lcd_refresh_done', src)
        self.assertIn('.num_fbs = P4_LCD_PAGES,', src)
        self.assertLess(src.index('scanout = frame[0];'), src.index('lcd_color_bars();'))
        copy = src[src.index('static const uint8_t *capture_scanout('):
                   src.index('static void example_bsp_enable_dsi_phy_power(')]
        copy += src[src.index('static int present_pixels('):src.index('/* ST7123 protocol:')]
        self.assertNotIn('esp_lcd_panel_draw_bitmap(', copy)
        run_c(PAGES + r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#define EXAMPLE_LCD_H_RES 480
#define EXAMPLE_LCD_V_RES 480
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 1
#define ESP_CACHE_MSYNC_FLAG_UNALIGNED 2
#define ESP_OK 0
static uint16_t panel[480*480], visible[480*480];
static p4_lcd_pages_t display_pages;
static uint8_t *scanout = (uint8_t *)panel;
static bool repaint_scanout, ui_pending;
static unsigned copy_errors, copy_recoveries;
static unsigned calls, failures, scans;
static int esp_cache_msync(void *p, size_t bytes, int flags)
{
    assert(flags == 3);
    size_t start = (uint8_t *)p - scanout;
    assert(start <= sizeof(panel) && bytes && bytes <= sizeof(panel) - start);
    ++calls;
    if (failures) {
        --failures;
        return -1;
    }
    memcpy((uint8_t *)visible + start, p, bytes);
    return 0;
}
static void refresh_done(void) { ++scans; }
''' + copy + r'''
int main(void)
{
    static uint16_t image[480*480];
    for (unsigned i=0;i<480*480;i++) image[i]=(uint16_t)(i+1);
    assert(!present_pixels((const uint8_t *)image,0,0,480,480,480));
    assert(!memcmp(visible,image,sizeof(visible)) && !scans && calls==1);
    memset(image,0,sizeof(image));
    refresh_done(); /* A late refresh cannot acknowledge a future copy. */
    assert(visible[479*480+479]==(uint16_t)(480*480) && visible[0]==1);
    uint16_t src[]={3,4,5,99,99,6,7,8};
    assert(!present_pixels((const uint8_t *)src,477,1,3,2,5));
    assert(visible[480+476]==957 && visible[480+477]==3 && visible[480+479]==5);
    assert(visible[960]==961 && visible[960+477]==6 && visible[960+479]==8);
    failures=1;
    assert(!present_pixels((const uint8_t *)src,4,3,1,1,1));
    assert(!repaint_scanout && calls==4 && copy_errors==1 && copy_recoveries==1);
    failures=3;
    assert(present_pixels((const uint8_t *)src,479,479,1,1,1)==-1 && calls==6);
    src[0]=0xbeef;
    assert(present_pixels((const uint8_t *)src,0,0,1,1,1)==-1 && calls==7);
    assert(repaint_scanout && visible[0]==1 && !capture_scanout());
    src[0]=0x5aa5;
    refresh_done();
    assert(!present_pixels((const uint8_t *)src,1,10,1,1,1) && calls==8);
    assert(!repaint_scanout && copy_errors==2 && copy_recoveries==2);
    assert(visible[0]==0xbeef && visible[480*480-1]==3 && visible[4800+1]==0x5aa5);
    assert(capture_scanout()==scanout && !memcmp(panel,visible,sizeof(panel)));
    /* Delayed scanout selection must not expose a partly painted frame.
     * Simulate a clear and redraw between two unrelated refresh pulses. */
    for (unsigned i=0; i<16; ++i) {
        uint16_t before = visible[32*480+15];
        memset(image,0,sizeof(image));
        refresh_done();
        assert(visible[32*480+15]==before && scanout==(uint8_t *)panel);
        image[32*480+15]=0xc010u+i;
        refresh_done();
        assert(visible[32*480+15]==before);
        assert(!present_pixels((const uint8_t *)&image[32*480+15],15,32,1,1,480));
        assert(visible[32*480+15]==0xc010u+i && visible[0]==0xbeef);
    }
    return 0;
}
''')

    def test_late_latch_damage_rejection_and_suspended_scan(self):
        src = (BOARD / 'main.c').read_text()
        present = src[src.index('static const uint8_t *capture_scanout('):
                      src.index('static void example_bsp_enable_dsi_phy_power(')]
        present += src[src.index('static int present_ui('):src.index('static int present_pixels(')]
        run_c(PAGES + r'''
#include <assert.h>
#define EXAMPLE_LCD_H_RES 480
#define EXAMPLE_LCD_V_RES 480
#define ESP_OK 0
static uint8_t canvas[480*960], page[3][480*960], saved[480*960];
static uint8_t *scanout = page[0], *latched = page[0], *requested = page[0];
static p4_lcd_pages_t display_pages;
static bool repaint_scanout, reject, pulse_inside, ui_pending;
static uint32_t panel_scans, published_frames, deferred_frames, publish_errors, copied_bytes;
static unsigned tick, resume_at;
static int64_t esp_timer_get_time(void) { return tick*1000LL; }
static void vTaskDelay(unsigned ticks)
{
    assert(ticks==1 && tick<3000);
    if (++tick==resume_at)
        ++panel_scans;
}
static int lcd_panel;
static int esp_lcd_panel_draw_bitmap(int handle,int x,int y,int w,int h,uint8_t *p)
{
    assert(handle==lcd_panel && x==0 && y==0 && w==480 && h==480);
    assert(p!=latched && p!=scanout && p!=canvas);
    assert(p==page[0] || p==page[1] || p==page[2]);
    assert(!memcmp(p,canvas,sizeof(canvas)));
    if (reject)
        return -1;
    requested=p;
    if (pulse_inside)
        ++panel_scans;
    return 0;
}
''' + present + r'''
int main(void)
{
    p4_lcd_pages_t max_page={0};
    p4_lcd_damage(&max_page,0,512);
    assert(max_page.pages[0].dirty==UINT64_MAX);
    for (unsigned i=0;i<3;++i)
        display_pages.pages[i].data=page[i];
    p4_lcd_damage(&display_pages,0,480);
    panel_scans=UINT32_MAX-1;
    /* The controller already picked A. Request B just before VSYNC. */
    memset(canvas,0x41,sizeof(canvas));
    assert(!present_ui(canvas,0,480,true));
    assert(scanout==page[1] && requested==page[1] && latched==page[0]);
    memcpy(saved,latched,sizeof(saved));
    canvas[17]=0xa5;
    assert(!present_ui(canvas,0,1,false));
    assert(present_ui(canvas,0,1,true)<0 && tick==40 && !capture_scanout());
    assert(!memcmp(saved,latched,sizeof(saved)));
    resume_at=tick+2;
    /* One pulse is too early to touch A. Only C can be written. */
    canvas[479*960+3]=0x3a;
    assert(!present_ui(canvas,479,1,true));
    assert(capture_scanout()==page[2] && tick==42 && !memcmp(saved,latched,sizeof(saved)));
    for (unsigned i=0;i<50;++i) {
        canvas[(50+i)*960]=i;
        assert(present_ui(canvas,50+i,1,true)<0);
    }
    assert(!memcmp(saved,latched,sizeof(saved)));
    assert(published_frames==2 && deferred_frames==51);
    /* B can still be scanned through the counter wrap. */
    latched=page[1];
    ++panel_scans;
    assert(!panel_scans);
    assert(!present_ui(canvas,70,1,true) && scanout==page[0]);
    latched=page[0];
    ++panel_scans;
    reject=true;
    canvas[121]=9;
    assert(present_ui(canvas,0,1,true)<0 && scanout==latched && publish_errors==1 && !capture_scanout());
    reject=false;
    pulse_inside=true;
    assert(!present_ui(canvas,0,1,true));
    assert(display_pages.pages[0].retired_at==panel_scans);
    assert(p4_lcd_writable(&display_pages,panel_scans)<0);
    pulse_inside=false;
    /* Cycle through short and widely separated damage. Each accepted
     * scanout must contain the latest value of every previously drawn pixel. */
    for (unsigned i=0;i<250;++i) {
        latched=requested;
        ++panel_scans;
        unsigned y=(i*61)%480, x=(i*47)%960;
        canvas[y*960+x]^=0x5a;
        assert(!present_ui(canvas,y,1,false));
        memcpy(saved,latched,sizeof(saved));
        canvas[(479-y)*960+x]^=0x31;
        assert(!present_ui(canvas,479-y,1,true));
        assert(!memcmp(saved,latched,sizeof(saved)));
        assert(!memcmp(scanout,canvas,sizeof(canvas)));
    }
    assert(copied_bytes < 60u*sizeof(canvas));
    return 0;
}
''')
