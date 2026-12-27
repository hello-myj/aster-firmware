# SPDX-License-Identifier: MIT
"""Exercise the FLUX empty category and synchronous launch feedback."""
import unittest

from test_waveshare import ROOT, run_c


UI = ROOT / 'systems/zephyr/ui'
FLUX = (UI / 'launcher/flux.c').read_text(encoding='utf8')


def fragment(start, end):
    offset = FLUX.index(start)
    return FLUX[offset:FLUX.index(end, offset)]


class FluxFeedback(unittest.TestCase):
    def test_empty_action_and_modal_geometry(self):
        run_c('#include "' + (UI / 'ui_layout.h').as_posix() + '"\n' + r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef struct { int w, h, y, flags; } lv_obj_t;
static lv_obj_t overlay, label_obj, button, symbol;
static aster_ui_launcher_home_t home_layout;
static int view_w, view_h, design_px;
enum { ACT_GROUP=32, LV_OBJ_FLAG_PRESS_LOCK=1 };
#define lv_obj_create(parent) ((void)(parent), &overlay)
#define lv_obj_remove_style_all(o) ((void)(o))
#define lv_obj_set_pos(o,x,y) ((void)(x),(void)(y))
#define lv_obj_set_size(o,a,b) ((o)->w=(a),(o)->h=(b))
#define lv_color_hex(c) (c)
#define lv_obj_set_style_bg_color(o,c,s) ((void)(c))
#define lv_obj_set_style_bg_opa(o,c,s) ((void)0)
#define lv_obj_set_style_radius(o,r,s) ((void)(r))
#define lv_obj_clear_flag(o,f) ((void)0)
#define lv_obj_add_flag(o,f) ((o)->flags|=(f))
#define aster_ui_font(px) (px)
#define lv_font_get_line_height(px) ((px)+8)
#define icon(...) (&symbol)
#define lv_obj_align(o,a,x,top) ((o)->y=(top))
#define lv_obj_set_style_text_align(o,a,s) ((void)(o))
static lv_obj_t *control(const char *s, int w, int px) {
    assert(!strcmp(s,"该分类暂无应用") && w >= 7 * px);
    label_obj.h = lv_font_get_line_height(px);
    return &label_obj;
}
#define aster_ui_control_label(o,s,w,px,c) control(s,w,px)
static lv_obj_t *action(aster_ui_rect_t r, const char *s, void *data) {
    assert(!strcmp(s,"返回全部") && (intptr_t)data == ACT_GROUP);
    assert(r.w >= 44 && r.h >= 44 && r.x >= 0 && r.x + r.w <= view_w);
    assert(r.y + r.h + home_layout.status_h <= view_h);
    assert(aster_ui_contains(r, view_w/2, home_layout.launch.y+home_layout.launch.h/2));
    button.y = r.y;
    return &button;
}
#define aster_ui_action_button(o,r,m,s,b,p,f,c,d) action(r,s,d)
''' + fragment('static int ax(', '/* Uniform 256') +
              fragment('static lv_obj_t *box(', 'static lv_obj_t *text(') +
              fragment('static void empty_group(', 'static void build_home(') + r'''
int main(void) {
    const int sizes[][2] = {{240,320},{320,240},{320,480},{480,480},{480,320},{1024,768}};
    for (unsigned i=0; i<sizeof(sizes)/sizeof(sizes[0]); ++i) {
        view_w=sizes[i][0]; view_h=sizes[i][1];
        int h = aster_ui_launcher_status_height(view_w, view_h);
        aster_ui_metrics_t m = aster_ui_metrics(view_w,view_h);
        home_layout = aster_ui_launcher_home(view_w,view_h,h,m.body_font+8);
        button.flags = 0; symbol.y = -1;
        empty_group(&m);
        assert(button.flags & LV_OBJ_FLAG_PRESS_LOCK);
        assert(label_obj.y >= home_layout.stage.y && label_obj.y + label_obj.h <= button.y);
        if (symbol.y >= 0)
            assert(symbol.y >= home_layout.stage.y && symbol.y+40 <= label_obj.y);
        lv_obj_t *cover = box(NULL,0,0,320,480,0,0);
        assert(cover->w == view_w && cover->h == view_h);
    }
    return 0;
}
''')

    def test_launch_rejection_resets_pull_and_offers_next_step(self):
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include <aster/error.h>
enum {HOME, SYSTEM};
typedef struct { const char *id; int builtin; } entry_t;
static entry_t app = {"test.app",0};
static entry_t *chosen;
static int prior_page, page, attempts, draws, pull, result;
static bool launching;
static const char *message;
static entry_t *current(void) { return chosen; }
static void show_page(int p) { page=p; }
static void notify(const char *s) { message=s; }
static void redraw(void) { ++draws; }
static int aster_service_app_start(const char *id) {
    assert(!strcmp(id,app.id)); ++attempts; return result;
}
#define aster_service_logf(...) ((void)0)
''' + fragment('static const char *launch_error(', 'static void removal_prompt(') + r'''
int main(void) {
    open_current();
    assert(!attempts && !message);
    chosen=&app; app.builtin=SYSTEM;
    open_current();
    assert(!attempts && page==SYSTEM);
    app.builtin=0;
    const struct { int error; const char *hint; } failures[] = {
        {ASTER_EABI, "更新应用"}, {ASTER_ENOTSUP, "换个版本"}, {ASTER_EBUSY, "系统忙"},
        {ASTER_ENOMEM, "内存不足"}, {ASTER_ESTATE, "未就绪"}, {ASTER_ENOENT, "重新安装"},
        {ASTER_EIO, "存储卡"}, {ASTER_ETIMEDOUT, "无响应"}, {ASTER_EPERM, "权限"},
        {ASTER_ECORRUPT, "异常"}, {ASTER_ESIGN, "签名"}, {ASTER_EUNSIGNED, "签名"}, {-999, "重试"}
    };
    for (unsigned i=0; i<sizeof(failures)/sizeof(failures[0]); ++i) {
        result=failures[i].error; launching=true; pull=160; message=NULL;
        open_current();
        assert(!launching && !pull && attempts==draws && message);
        assert(strstr(message,failures[i].hint) && !strstr(message,"日志"));
        assert(strlen(message)<=11*3);
    }
    message=NULL; result=ASTER_OK; open_current();
    assert(!message && attempts==draws+1);
    return 0;
}
''')
