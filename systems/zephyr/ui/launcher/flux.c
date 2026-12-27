#include "aster_services.h"
#include "aster_port_util.h"
#include "aster_os.h"
#include "aster_device.h"
#include "aster_power.h"
/* SPDX-License-Identifier: MIT
 * FLUX Rev.04, native LVGL port of the supplied 320x480 design.
 * Widget, registry and filesystem mutations run only on the UI worker.
 * Icons keep their original RGB565/A8 planes; only five ribbons are resident.
 */
#include <lvgl.h>
#include <aster/icon.h>
#include <aster/error.h>
#include <aster/event.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#if defined(ASTER_SYSTEM_ESP_IDF)
#include "esp_app_desc.h"
#include "sdkconfig.h"
#endif
#include "launcher.h"
#include "ui_controls.h"
#include "ui_slider.h"
#include "ui_lvgl.h"
#include "ui_font.h"
#include "flux_font.h"
#include "flux_draw.h"
#include "flux_art.h"
#include "font_sd.h"
#include "ui_splash.h"
#include "wifi_settings.h"
#include "qpanel.h"
#if defined(CONFIG_ASTER_TOUCH_CALIBRATION)
#include "aster_touch_cal.h"
#include "aster_touch_cal_ui.h"
#endif
#include "gesture.h"
#include "touch_ui.h"
#include "aster_platform.h"
#include <aster/font_metrics.h>
#if defined(CONFIG_ASTER_FIRST_BOOT)
#include "setup_ui.h"
#endif
#include "flux_icons.inc"
#include "flux_motion.h"
#include "flux_sounds.inc"

#define BG 0x131317
#define FG 0xf3f3e8
#define ACCENT 0xd8ff8c
#define DIM 0xa0ae92
#define INK 0x211d28
#define MAX_ENTRIES (ASTER_SERVICE_MAX_APPS + 4)
#define RIBBONS 5
#define FLUX_FRAME_MS 16
#define KV_ID "aster.launcher.flux"
#ifndef CONFIG_ASTER_FLUX_ART_CACHE
#define CONFIG_ASTER_FLUX_ART_CACHE 0
#endif
static uint32_t art_bakes, art_hits;
static bool font_refresh_pending;

enum { HOME, FILTERS, MIXER, FILES, CLOCK, SYSTEM };

enum {
    ACT_NONE,
    ACT_BACK,
    ACT_FILTERS,
    ACT_MIXER,
    ACT_PREV,
    ACT_NEXT,
    ACT_OPEN,
    ACT_WIFI,
    ACT_QUIET,
    ACT_MOTION,
    ACT_SYSTEM,
    ACT_CANCEL,
    ACT_UNINSTALL,
    ACT_ASK_PURGE,
    ACT_PURGE,
    ACT_ASK_CLEAR,
    ACT_CLEAR,
    ACT_TIMEOUT,
    ACT_SCREEN_OFF,
    ACT_BT,
    ACT_RESTART,
    ACT_SHUTDOWN,
    ACT_SLEEP,
    ACT_USB_STORAGE,
    ACT_TOUCH_CAL,
    ACT_GROUP = 32
};

enum {
    ICON_SETTINGS,
    ICON_LEFT,
    ICON_RIGHT,
    ICON_CLOCK,
    ICON_FILES,
    ICON_TERMINAL,
    ICON_BT,
    ICON_MOON,
    ICON_WIFI,
    ICON_MOVE,
    ICON_BATTERY,
    ICON_BOX,
    ICON_ARROW,
    ICON_ASTER
};

typedef struct {
    char id[64], name[40];
    const char *code;
    char description[ASTER_SERVICE_DESCRIPTION_MAX];
    uint32_t color;
    uint8_t group, builtin, icon;
    bool has_icon;
} entry_t;

typedef struct {
    const char *id, *code;
    uint32_t color;
    uint8_t group;
} known_t;

static const known_t known[] = {
    {"aster.player", "MUSIC", 0xb6a4ff, 1},    {"aster.reader", "READING", 0x8debc1, 1},
    {"aster.hifi", "MUSIC", 0xb6a4ff, 1},      {"aster.video", "VIDEO", 0x8fbfff, 1},
    {"aster.camera", "CAMERA", 0xf3a8ef, 1},   {"aster.recorder", "RECORDER", 0xff9e6d, 1},
    {"aster.gallery", "GALLERY", 0xf3a8ef, 1}, {"aster.starcatch", "PLAY", 0xffce8e, 2},
    {"aster.game.2048", "PLAY", 0xff9e6d, 2},  {"aster.snake", "PLAY", 0xc6e986, 2},
    {"aster.imucube", "SENSOR", 0x76dbde, 3},  {"aster.chess", "PLAY", 0xffb3b7, 2},
    {"aster.neon-duel", "PLAY", 0xbc99ff, 2},  {"aster.gfxshow", "GRAPHICS", 0xefafd4, 3},
    {"aster.apitest", "DEVICE", 0x9ddde9, 3},
};
static const char *const group_names[] = {"全部", "媒体", "玩乐", "探索"};
static const uint32_t group_colors[] = {ACCENT, 0xaaadff, 0xffa891, 0x89eac6};
/* Launcher state, not a DMA buffer. PSRAM so it does not sit in internal DRAM
 * for the whole time the desktop is up. */
static entry_t entries[MAX_ENTRIES] __attribute__((section(".ext_ram.bss")));
static int entry_n, ids[MAX_ENTRIES], count, group, selected[4];
/* phase is in thousandths of an index, preserving sub-pixel drag motion. */
static int phase, from_phase, target_phase, pull, from_pull;
static int catalog_warmed;
/* Design is 320x480. Each axis scales onto the glass, so a 240x320 panel
 * fills the screen instead of letterboxing a shrunken bitmap. Glyphs stay
 * square; only the spacing follows the two edges. */
static int view_w = 320, view_h = 480;
static aster_ui_launcher_home_t home_layout;
static aster_ui_rect_t ribbon_touch, launch_touch, filter_touch;
static int launch_distance;
/* Ribbon art is baked in the 360x140 design. The fused rotator only accepts
 * that size; a scaled bake falls through to an LVGL alloc that halts. */
static int design_px;

static int ax(int v)
{
    if (design_px || !view_w)
        return v;
    return (int)((int64_t)v * view_w / 320);
}

static int ay(int v)
{
    if (design_px || !view_h)
        return v;
    return (int)((int64_t)v * view_h / 480);
}

static int as(int v)
{
    int64_t sx, sy, m;
    int r;
    if (design_px || !view_w || !view_h)
        return v;
    sx = (int64_t)view_w * 480;
    sy = (int64_t)view_h * 320;
    m = sx < sy ? sx : sy;
    r = (int)((int64_t)v * m / (320 * 480));
    return v && !r ? 1 : r;
}

/* Uniform 256=1x fit. Both ribbon axes share it so the tilt stays square
 * and the fused drawer's tile skip remains valid. */
static int fit256(void)
{
    int sx, sy, f;
    if (!view_w || !view_h)
        return 256;
    sx = view_w * 256 / 320;
    sy = view_h * 256 / 480;
    f = sx < sy ? sx : sy;
    return f < 1 ? 1 : f;
}

static void to_design(uint32_t *x, uint32_t *y)
{
    if (!view_w || !view_h || !x || !y)
        return;
    *x = (uint32_t)((uint64_t)*x * 320 / (uint32_t)view_w);
    *y = (uint32_t)((uint64_t)*y * 480 / (uint32_t)view_h);
    if (*x > 319)
        *x = 319;
    if (*y > 479)
        *y = 479;
}

static unsigned scroll_duration = FLUX_SNAP_MS;
static bool coasting, draw_pending;
static uint64_t animation_ms, last_draw, hold_ms, clock_sec = UINT64_MAX;
static bool animating, launching, visible, initialized, want_show = true, motion = true, quiet;
static volatile bool dirty;
static atomic_int want_page = -1;
enum { VIEW_HOME, VIEW_FILTERS, VIEW_GROUP };
static const char *const view_names[] = {"home", "apps", "all", "media", "games", "explore"};
_Static_assert(ARRAY_SIZE(view_names) == VIEW_GROUP + ARRAY_SIZE(group_names), "launcher views");
static int page, prior_page, action, brightness = 90, saved_volume = 60;
static int brightness_pending = -1, volume_pending = -1;
static bool volume_save;
static aster_launcher_slider_stats_t slider_stats;
static uint64_t save_due;
static char remove_id[64], remove_name[40];
static uint32_t remove_generation;
static lv_obj_t *root, *body, *stage, *bar_time, *description, *position, *pull_label, *handle;
static lv_obj_t *back_button;
static lv_obj_t *filter_label, *modal, *toast, *clock_value, *clock_date, *wifi_state;
static lv_obj_t *battery_label, *power_label, *timeout_button;
static lv_obj_t *system_memory_label;
static uint64_t system_memory_sample;
static lv_obj_t *battery_body, *battery_terminal, *battery_fill;
static bool battery_charging;
static aster_power_idle_t power_idle;
static uint8_t timeout_index;
static bool power_contacts_down;
static const uint32_t screen_timeouts[] = {0, 30000, 60000, 120000, 300000};
static const char *const screen_timeout_names[] = {"永不", "30 秒", "1 分钟", "2 分钟", "5 分钟"};
static uint64_t toast_until;
/* Constant messages survive an intervening registry-driven tree rebuild. */
static const char *pending_notice;
static lv_image_dsc_t chrome[ARRAY_SIZE(flux_icon_sizes)][ARRAY_SIZE(flux_icon_data[0])]
    __attribute__((section(".ext_ram.bss")));

static struct {
    lv_obj_t *obj;
    lv_draw_buf_t *art;
    int entry;
    bool dirty_art, placeholder;
} ribbons[RIBBONS];

static struct {
    bool down, handle, moved, blocked, stopped;
    int x, y, axis, base, hit;
    uint64_t started;
    struct flux_velocity track;
} drag;
static struct aster_touch_ui_state launcher_touch_ui;
static uint32_t launcher_touch_x, launcher_touch_y;
static void show_page(int next);
static void redraw(void);
static void settle(int target);

enum { S_TICK, S_TAP, S_OPEN, S_CLOSE, S_TUNE };

static int sound_entry = -1, sound_group = -1, sound_phase;
static uint64_t sound_tick_ms, sound_sample_ms;
static bool sound_return, sound_launch_started;
static int sound_pending = -1;

static void sound_play(int which, int64_t speed)
{
    if (quiet || volume_pending == 0 || !aster_device_audio_get_volume()) {
        aster_device_audio_ui_stop();
        return;
    }
    const int16_t *pcm;
    size_t frames;
    unsigned gain = 1000;
    uint64_t now = aster_os_uptime_ms();
    if (which == S_TICK) {
        /* Gain reaches its floor at 1625 px/s. Clamp before abs and scaling
         * so a jump across the wrap point cannot overflow either operation. */
        int velocity = speed < -1625 || speed > 1625 ? 1625 : abs((int)speed);
        if (sound_tick_ms && now - sound_tick_ms < (velocity > 650 ? 160 : 95))
            return;
        gain = 1000 - velocity * 4 / 10;
    }
    switch (which) {
#define SOUND_CASE(id, name) \
    case id: \
        pcm = sound_##name; \
        frames = ARRAY_SIZE(sound_##name); \
        break
        SOUND_CASE(S_TICK, tick);
        SOUND_CASE(S_TAP, tap);
        SOUND_CASE(S_OPEN, open);
        SOUND_CASE(S_CLOSE, close);
        SOUND_CASE(S_TUNE, tune);
#undef SOUND_CASE
    default:
        return;
    }
    int err = aster_device_audio_ui_play(pcm, frames, gain, which == S_TICK ? 0 : 1);
    if (!err && which == S_TICK)
        sound_tick_ms = now;
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, ax(x), ay(y));
    lv_obj_set_size(o, ax(w), ay(h));
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, as(radius), 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const char *value, int x, int y, int w, uint32_t color,
                      int size, int zoom)
{
    lv_obj_t *o = lv_label_create(parent);
    unsigned px = aster_flux_font_pixels(size, zoom, value);
    const lv_font_t *native = aster_flux_font((unsigned)as((int)px), value);
    lv_obj_set_pos(o, ax(x), ay(y));
    lv_obj_set_width(o, ax(w));
    lv_obj_set_style_text_font(o, native ? native : aster_ui_font(size), 0);
    lv_obj_set_user_data(o, (void *)(uintptr_t)((size << 24) | (zoom << 12) | w));
    lv_obj_set_style_text_color(o, lv_color_hex(color), 0);
    lv_label_set_long_mode(o, LV_LABEL_LONG_DOT);
    lv_label_set_text(o, value);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
    if (!native)
        aster_ui_font_warm(size, value);
    return o;
}

static void set_label_text(lv_obj_t *o, const char *value, bool caption)
{
    if (o && strcmp(lv_label_get_text(o), value)) {
        uintptr_t spec = (uintptr_t)lv_obj_get_user_data(o);
        int size = spec >> 24, zoom = (spec >> 12) & 4095;
        unsigned px = aster_flux_font_pixels(size, zoom, value);
        if (caption && px < 14)
            px = 14;
        const lv_font_t *native = aster_flux_font((unsigned)as((int)px), value);
        lv_obj_set_style_text_font(o, native ? native : aster_ui_font(size), 0);
        if (!native)
            aster_ui_font_warm(size, value);
        lv_label_set_text(o, value);
    }
}

static void set_text(lv_obj_t *o, const char *value)
{
    set_label_text(o, value, false);
}

static lv_obj_t *icon(lv_obj_t *parent, int number, int x, int y, int size, uint32_t color)
{
    lv_obj_t *o = lv_image_create(parent);
    unsigned face = 0;
    int want = as(size), bestd = 10000;
    for (unsigned i = 0; i < ARRAY_SIZE(flux_icon_sizes); i++) {
        int d = flux_icon_sizes[i] - (unsigned)want;
        if (d < 0)
            d = -d;
        if (d < bestd) {
            bestd = d;
            face = i;
        }
    }
    lv_image_set_src(o, &chrome[face][number]);
    lv_obj_set_pos(o, ax(x), ay(y));
    lv_image_set_scale(o, 256);
    lv_image_set_pivot(o, 0, 0);
    lv_obj_set_style_image_recolor(o, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(o, LV_OPA_COVER, 0);
    return o;
}

static void clicked(lv_event_t *e)
{
    action = (int)(intptr_t)lv_event_get_user_data(e);
    aster_service_logf(3, "flux: action %d", action);
}

static void notify(const char *value)
{
    if (toast)
        lv_obj_delete(toast);
    toast = box(root, 22, 343, 276, 48, ACCENT, 9);
    lv_obj_t *message = text(toast, value, 0, 0, 252, 0x354324, 16, 220);
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(message);
    toast_until = aster_os_uptime_ms() + 2200;
}

static int nearest(int p)
{
    return (p + (p < 0 ? -500 : 500)) / 1000;
}

static int wrap(int i, int n)
{
    return n ? ((i % n) + n) % n : 0;
}

static int distance(int index, int p, int n)
{
    if (n <= 0)
        return 0;
    int span = n * 1000, d = index * 1000 - p;
    while (d < -span / 2)
        d += span;
    while (d >= (span + 1) / 2)
        d -= span;
    return d;
}

static entry_t *current(void)
{
    return count ? &entries[ids[wrap(selected[group], count)]] : NULL;
}

static void save_now(void)
{
    uint8_t state[] = {group,       selected[0], selected[1], selected[2],
                       selected[3], brightness,  motion,      quiet};
    (void)aster_service_kv_set(KV_ID, "state", state, sizeof(state));
    (void)aster_service_kv_set(KV_ID, "screen-timeout", &timeout_index, 1);
    save_due = 0;
}

/* Coalesce preference writes until the gesture and settling finish. */
static void save(void)
{
    save_due = aster_os_uptime_ms() + 750;
}

static void read_entries(void)
{
    entry_n = 0;
    /* Known IDs retain theme ordering/colors; all application names and
  * introductions belong to package metadata, including known IDs. */
    for (size_t k = 0; k < ARRAY_SIZE(known); k++) {
        aster_service_app_t rec;
        if (!aster_service_app_find(known[k].id, &rec))
            continue;
        const aster_service_app_t *r = &rec;
        entry_t *e = &entries[entry_n++];
        memset(e, 0, sizeof(*e));
        snprintf(e->id, sizeof(e->id), "%.*s", (int)sizeof(e->id) - 1, r->id);
        snprintf(e->name, sizeof(e->name), "%.*s", (int)sizeof(e->name) - 1, r->name);
        e->code = known[k].code;
        snprintf(e->description, sizeof(e->description), "%.*s", (int)sizeof(e->description) - 1,
                 r->description);
        e->color = known[k].color;
        e->group = known[k].group;
        e->icon = ICON_BOX;
        e->has_icon = r->has_icon;
    }
    for (int i = 0; i < aster_service_app_count() && entry_n < MAX_ENTRIES - 4; i++) {
        aster_service_app_t rec;
        if (!aster_service_app_snapshot(i, &rec))
            continue;
        const aster_service_app_t *r = &rec;
        bool present = false;
        for (int j = 0; j < entry_n; j++)
            if (!strcmp(entries[j].id, r->id))
                present = true;
        if (present)
            continue;
        entry_t *e = &entries[entry_n++];
        memset(e, 0, sizeof(*e));
        snprintf(e->id, sizeof(e->id), "%.*s", (int)sizeof(e->id) - 1, r->id);
        snprintf(e->name, sizeof(e->name), "%.*s", (int)sizeof(e->name) - 1, r->name);
        e->group = !strcmp(r->category, "game") ? 2 : 3;
        e->code = e->group == 2 ? "PLAY" : "LOCAL APP";
        snprintf(e->description, sizeof(e->description), "%.*s", (int)sizeof(e->description) - 1,
                 r->description);
        e->color = 0xd8c0ff;
        e->icon = ICON_BOX;
        e->has_icon = r->has_icon;
    }
    const entry_t builtin[] = {
        {.id = "files",
         .name = "SD 卡概览",
         .code = "STORAGE",
         .description = "查看 SD 卡挂载状态和根目录。",
         .color = 0x8fbfff,
         .group = 3,
         .builtin = FILES,
         .icon = ICON_FILES},
        {.id = "settings",
         .name = "设置",
         .code = "DEVICE MIXER",
         .description = "调到你喜欢的频率。",
         .color = 0xd8c0ff,
         .group = 3,
         .builtin = MIXER,
         .icon = ICON_SETTINGS},
        {.id = "terminal",
         .name = "系统日志",
         .code = "SYSTEM",
         .description = "系统的声音，从这里传来。",
         .color = 0xb6e8ca,
         .group = 3,
         .builtin = SYSTEM,
         .icon = ICON_TERMINAL},
        {.id = "clock",
         .name = "时钟",
         .code = "CLOCK",
         .description = "留一点时间，给此刻。",
         .color = 0xb0cbff,
         .group = 3,
         .builtin = CLOCK,
         .icon = ICON_CLOCK},
    };
    for (size_t i = 0; i < ARRAY_SIZE(builtin); i++)
        entries[entry_n++] = builtin[i];
    /* Application names come from package metadata and use the generic
  * SD face. Fixed system entries use existing UI fonts. Prewarm titles;
  * introductions warm when selected to avoid evicting the visible text. */
    for (int i = 0; i < entry_n; i++)
        if (!entries[i].builtin)
            aster_ui_font_warm(ASTER_FONT_UI_PX, entries[i].name);
}

static void filter_entries(void)
{
    count = 0;
    for (int i = 0; i < entry_n; i++)
        if (!group || entries[i].group == group)
            ids[count++] = i;
    selected[group] = wrap(selected[group], count);
    phase = selected[group] * 1000;
    animating = false;
    pull = 0;
}

/* Prewarm the same five-entry window used by the ribbon cache. Dynamic
 * captions and pull labels stay on the generic SD face; fetch them before
 * interaction rather than on the first selection crossing. */
static void warm_visible_text(void)
{
    if (!count)
        return;
    for (int rel = -2; rel <= 2; rel++) {
        entry_t *e = &entries[ids[wrap(nearest(phase) + rel, count)]];
        if (e->builtin)
            continue;
        char buf[64];
        aster_ui_font_warm(ASTER_FONT_UI_PX, e->name);
        if (e->description[0])
            aster_ui_font_warm((uint8_t)as((int)aster_flux_font_pixels(16, 160, "应用")),
                               e->description);
        snprintf(buf, sizeof(buf), "拉开%s", e->name);
        aster_ui_font_warm((uint8_t)as((int)aster_flux_font_pixels(16, 180, "应用")), buf);
    }
}

/* The baked ribbon is a 360x140 RGB565 image. It used to come out of the
 * LVGL pool via lv_snapshot_take(); five of them do not fit in the widget
 * pool, so the pixels live in the shared PSRAM heap and only the small
 * descriptor stays in the pool. */
static void ribbon_art_drop(lv_draw_buf_t *art)
{
    if (!art)
        return;
    aster_flux_draw_forget(art->data);
    aster_os_free_external(art->unaligned_data);
    lv_free(art);
}
static lv_draw_buf_t *ribbon_alloc(void)
{
    uint32_t stride = lv_draw_buf_width_to_stride(FLUX_ART_WIDTH, LV_COLOR_FORMAT_RGB565);
    size_t bytes = (size_t)stride * FLUX_ART_HEIGHT;
    void *px = aster_os_alloc_external(bytes);
    lv_draw_buf_t *db = px ? lv_malloc_zeroed(sizeof(*db)) : NULL;
    if (!db || lv_draw_buf_init(db, FLUX_ART_WIDTH, FLUX_ART_HEIGHT, LV_COLOR_FORMAT_RGB565,
                                stride, px, (uint32_t)bytes) != LV_RESULT_OK) {
        aster_os_free_external(px);
        if (db)
            lv_free(db);
        return NULL;
    }
    return db;
}

static uint32_t art_bytes;
#if CONFIG_ASTER_FLUX_ART_CACHE > 0
/* Keep the original byte budget even when the catalog is much longer than
 * the visible window. A saved copy has no LVGL object or SD file reference. */
#define ART_BUDGET (CONFIG_ASTER_FLUX_ART_CACHE * FLUX_ART_PIXELS * sizeof(uint16_t))
struct saved_art {
    uint32_t stamp;
    uint16_t background, words;
    uint16_t spans[];
};
static struct saved_art *art_cache[MAX_ENTRIES];
static uint32_t art_clock;

static void ribbon_cache_drop(unsigned i)
{
    struct saved_art *item = art_cache[i];
    if (item) {
        art_bytes -= sizeof(*item) + item->words * sizeof(uint16_t);
        aster_os_free_external(item);
        art_cache[i] = NULL;
    }
}

static void ribbon_cache_clear(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(art_cache); i++)
        ribbon_cache_drop(i);
    art_clock = 0;
}

static void ribbon_cache_store(int entry, lv_draw_buf_t *art)
{
    if (!art || entry < 0 || entry >= entry_n || art_cache[entry] ||
        art->header.stride != FLUX_ART_WIDTH * sizeof(uint16_t))
        return;
    const uint16_t *pixels = (const uint16_t *)art->data;
    size_t words = flux_art_pack(pixels, NULL);
    /* A fully textured image can be cheaper to redraw than to pack. */
    size_t bytes = sizeof(struct saved_art) + words * sizeof(uint16_t);
    if (bytes >= art->data_size || words > UINT16_MAX)
        return;
    while (art_bytes + bytes > ART_BUDGET) {
        int oldest = -1;
        for (unsigned i = 0; i < ARRAY_SIZE(art_cache); i++)
            if (art_cache[i] && (oldest < 0 || art_clock - art_cache[i]->stamp >
                                               art_clock - art_cache[oldest]->stamp))
                oldest = (int)i;
        if (oldest < 0)
            return;
        ribbon_cache_drop((unsigned)oldest);
    }
    struct saved_art *item = aster_os_alloc_external(bytes);
    if (!item)
        return;
    item->background = pixels[0];
    item->words = (uint16_t)words;
    item->stamp = ++art_clock;
    flux_art_pack(pixels, item->spans);
    art_cache[entry] = item;
    art_bytes += bytes;
}

static lv_draw_buf_t *ribbon_cache_restore(int entry)
{
    struct saved_art *item = art_cache[entry];
    if (!item)
        return NULL;
    lv_draw_buf_t *art = ribbon_alloc();
    if (!art)
        return NULL;
    flux_art_unpack((uint16_t *)art->data, item->background, item->spans, item->words);
    item->stamp = ++art_clock;
    art_hits++;
    return art;
}
#else
static void ribbon_cache_clear(void)
{
}

static void ribbon_cache_store(int entry, lv_draw_buf_t *art)
{
    (void)entry;
    (void)art;
}

static lv_draw_buf_t *ribbon_cache_restore(int entry)
{
    (void)entry;
    return NULL;
}
#endif

void aster_launcher_slider_stats(aster_launcher_slider_stats_t *out)
{
    if (out)
        *out = slider_stats;
}

void aster_launcher_art_stats(uint32_t *bakes, uint32_t *hits, uint32_t *cached_bytes)
{
    *bakes = art_bakes;
    *hits = art_hits;
    *cached_bytes = art_bytes;
}

static lv_draw_buf_t *ribbon_bake(lv_obj_t *obj)
{
    lv_obj_update_layout(obj);
    if (lv_obj_get_width(obj) != FLUX_ART_WIDTH || lv_obj_get_height(obj) != FLUX_ART_HEIGHT)
        return NULL;
    lv_draw_buf_t *db = ribbon_alloc();
    if (!db && art_bytes) {
        ribbon_cache_clear();
        db = ribbon_alloc();
    }
    if (!db || lv_snapshot_take_to_draw_buf(obj, LV_COLOR_FORMAT_RGB565, db) != LV_RESULT_OK) {
        aster_service_logf(2, "ribbon bake failed");
        ribbon_art_drop(db);
        return NULL;
    }
    art_bakes++;
    return db;
}

static void release_ribbon(int i)
{
    ribbon_art_drop(ribbons[i].art);
    ribbons[i].art = NULL;
}

static uint8_t *load_icon_locked(const char *id, lv_image_dsc_t *image)
{
    char dir[192], path[224];
    aster_os_entry_t st;
    aster_os_file_t f;
    if (aster_service_app_code_dir(dir, sizeof(dir), id))
        return NULL;
    snprintf(path, sizeof(path), "%s/icon.bin", dir);
    if (aster_os_stat(path, &st) || st.size < ASTER_ICON_HDR_SIZE || st.size > 65536)
        return NULL;
    uint8_t *data = aster_os_alloc_external(st.size);
    if (!data)
        return NULL;
    aster_os_file_init(&f);
    int err = aster_os_file_open(&f, path, ASTER_OS_READ);
    if (!err) {
        err = aster_os_file_read(&f, data, st.size);
        aster_os_file_close(&f);
    }
    aster_icon_hdr_t h;
    if (err < 0 || (size_t)err != st.size || aster_icon_parse(data, st.size, &h) || h.w > 128 ||
        h.h > 128) {
        aster_os_free_external(data);
        return NULL;
    }
    lv_color_format_t format = h.cf == ASTER_ICON_CF_A8         ? LV_COLOR_FORMAT_A8
                               : h.cf == ASTER_ICON_CF_RGB565   ? LV_COLOR_FORMAT_RGB565
                               : h.cf == ASTER_ICON_CF_RGB565A8 ? LV_COLOR_FORMAT_RGB565A8
                                                                : LV_COLOR_FORMAT_UNKNOWN;
    if (format == LV_COLOR_FORMAT_UNKNOWN) {
        aster_os_free_external(data);
        return NULL;
    }
    *image =
        (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC,
                                    .cf = format,
                                    .w = h.w,
                                    .h = h.h,
                                    .stride = h.w * (h.cf == ASTER_ICON_CF_A8 ? 1 : 2)},
                         .data_size = h.data_size,
                         .data = data + ASTER_ICON_HDR_SIZE};
    return data;
}

static uint8_t *load_icon(const char *id, lv_image_dsc_t *image)
{
    /* Keep an icon read on the generation selected by the registry, including
  * the short interval in which an installer publishes and rescans. */
    aster_service_files_lock();
    uint8_t *loaded = load_icon_locked(id, image);
    aster_service_files_unlock();
    return loaded;
}

static lv_draw_buf_t *bake_entry(int idx, bool *placeholder)
{
    entry_t *e = &entries[idx];
    lv_image_dsc_t image;
    uint8_t *pixels = e->has_icon ? load_icon(e->id, &image) : NULL;
    /* Never cache a temporary fallback after an SD or allocation failure.
     * Only a visible card needs a placeholder at all. */
    if (placeholder)
        *placeholder = e->has_icon && !pixels;
    else if (e->has_icon && !pixels)
        return NULL;
    /* Bake text, color and original icon once per entry/font arrival.
  * Move/rotate the resulting RGB565 image directly: no nested label
  * layers and no re-rasterizing a 360x140 object tree on every drag. */
    design_px = 1;
    lv_obj_t *o = box(stage, 0, 0, FLUX_ART_WIDTH, FLUX_ART_HEIGHT, e->color, 0);
    char meta[64], code[96];
    int number = 0;
    for (int i = 0; i < count; i++)
        if (ids[i] == idx)
            number = i + 1;
    snprintf(meta, sizeof(meta), "%02d / %s", number, e->code);
    text(o, meta, 43, 12, 240, INK, 16, 128);
    if (pixels) {
        lv_obj_t *img = lv_image_create(o);
        lv_image_set_src(img, &image);
        /* SDK icons are normally 48px. Keep that native size rather than
   * enlarging to 56px before the whole ribbon is transformed again. */
        lv_image_set_pivot(img, 0, 0);
        lv_image_set_scale(img, 48 * 256 / image.header.w);
        lv_image_set_antialias(img, true);
        lv_obj_set_pos(img, ax(47), ay(47));
        if (image.header.cf == LV_COLOR_FORMAT_A8) {
            lv_obj_set_style_image_recolor(img, lv_color_hex(INK), 0);
            lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
        }
    } else
        icon(o, e->icon, 51, 51, 40, INK);
    /* System titles use their UI font. Installed app titles are always
  * package metadata rendered by the generic SD face; no app glyphs need
  * to be added to, or compiled into, the firmware. */
    if (e->builtin)
        text(o, e->name, 112, 43, 190, INK, 20, 384);
    else {
        lv_obj_t *lab = lv_label_create(o);
        aster_ui_font_warm(ASTER_FONT_UI_PX, e->name);
        lv_obj_set_style_text_font(lab, aster_ui_font(ASTER_FONT_UI_PX), 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(INK), 0);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(lab, 112, 51);
        lv_obj_set_width(lab, 190);
        lv_label_set_text(lab, e->name);
        lv_obj_clear_flag(lab, LV_OBJ_FLAG_CLICKABLE);
    }
    icon(o, ICON_ARROW, 306, 56, 21, INK);
    snprintf(code, sizeof(code), "ASTER / %s", e->id);
    for (char *p = code; *p; p++)
        if (*p >= 'a' && *p <= 'z')
            *p -= 32;
    text(o, code, 43, 113, 274, INK, 16, 128);
    box(o, 310, 0, 1, 140, 0x504354, 0);
    box(o, 323, 0, 1, 140, 0x504354, 0);
    lv_draw_buf_t *art = ribbon_bake(o);
    design_px = 0;
    lv_obj_delete(o);
    aster_os_free_external(pixels);
    return art;
}

static void bind_ribbon(int slot, int idx)
{
    bool same = ribbons[slot].entry == idx;
    if (same && ribbons[slot].art &&
        (!ribbons[slot].dirty_art || drag.down || animating || launching))
        return;
    lv_image_set_src(ribbons[slot].obj, NULL);
    if (!same && !ribbons[slot].dirty_art && !ribbons[slot].placeholder)
        ribbon_cache_store(ribbons[slot].entry, ribbons[slot].art);
    release_ribbon(slot);
    ribbons[slot].entry = idx;
    ribbons[slot].dirty_art = false;
    ribbons[slot].placeholder = false;
    lv_draw_buf_t *cached = same ? NULL : ribbon_cache_restore(idx);
    ribbons[slot].art = cached ? cached : bake_entry(idx, &ribbons[slot].placeholder);
    if (ribbons[slot].art) {
        aster_flux_draw_prepare(ribbons[slot].art->data, ribbons[slot].art->header.stride);
        lv_image_set_src(ribbons[slot].obj, ribbons[slot].art);
    }
}

#if CONFIG_ASTER_FLUX_ART_CACHE > 0 && defined(CONFIG_IDF_TARGET_ESP32P4)
/* Warm one bounded text slice OR one off-screen card on an idle turn. Walk
 * outwards once from the five initial ribbons. No queue or extra task can
 * outlive the desktop, and a missed allocation just leaves a cold card. */
static struct {
    int center, next;
    size_t offset;
} warm;

static void warm_idle(uint64_t now)
{
    if (page != HOME || !stage || warm.next >= count || now < last_draw + 500 ||
        drag.down || animating || launching || modal || dirty || power_contacts_down ||
        aster_qpanel_is_open())
        return;
    /* Start just outside the visible window, then revisit its captions.
     * A built-in title can be ready before the SD face has its description. */
    int step = (warm.next + RIBBONS) % count;
    int delta = (step + 1) / 2;
    int idx = ids[wrap(warm.center + (step & 1 ? delta : -delta), count)];
    const entry_t *e = &entries[idx];
    char line[sizeof(e->description) + sizeof(e->name) + sizeof("拉开")];
    snprintf(line, sizeof(line), "%s拉开%s", e->description, e->name);
    size_t end = strlen(line);
    if (warm.offset < end) {
        /* Never split a multibyte character. The next poll can accept touch
         * before another batch of cold SD glyphs is requested. */
        end = MIN(end, warm.offset + 12);
        while (end > warm.offset && ((uint8_t)line[end] & 0xc0) == 0x80)
            --end;
        if (end > warm.offset) {
            line[end] = 0;
            aster_ui_font_warm((uint8_t)as(14), line + warm.offset);
            warm.offset = end;
            return;
        }
    }
    warm.offset = 0;
    warm.next++;
    if (art_cache[idx])
        return;
    for (int i = 0; i < RIBBONS; ++i)
        if (ribbons[i].entry == idx)
            return;
    /* The snapshot is built and removed synchronously on the LVGL worker.
     * Its temporary children must not invalidate a stable desktop. */
    lv_display_t *display = lv_obj_get_display(stage);
    lv_display_enable_invalidation(display, false);
    lv_draw_buf_t *art = bake_entry(idx, NULL);
    lv_display_enable_invalidation(display, true);
    ribbon_cache_store(idx, art);
    ribbon_art_drop(art);
}

static void warm_reset(void)
{
    warm.center = selected[group];
    warm.next = 0;
    warm.offset = 0;
}
#else
static void warm_idle(uint64_t now) { (void)now; }
static void warm_reset(void) {}
#endif

static void caption(void)
{
    entry_t *e = current();
    if (!e)
        return;
    char buf[64];
    set_label_text(description, e->description, true);
    lv_obj_set_height(description,
                      lv_font_get_line_height(lv_obj_get_style_text_font(description, 0)));
    snprintf(buf, sizeof(buf), "%02d / %02d", selected[group] + 1, count);
    set_text(position, buf);
    if (home_layout.narrow_portrait) {
        set_label_text(pull_label, "向右拉开", true);
    } else {
        snprintf(buf, sizeof(buf), "拉开%s", e->name);
        set_label_text(pull_label, buf, true);
    }
    lv_obj_set_height(pull_label,
                      lv_font_get_line_height(lv_obj_get_style_text_font(pull_label, 0)));
    set_text(filter_label, group_names[group]);
}

/* Keep entries that remain in the five-ribbon window. Crossing an index
 * replaces only the one newcomer, not every slot's text/icon texture. */
static int cache_slot(const int resident[RIBBONS], const int *wanted, int n, int entry)
{
    for (int k = 0; k < RIBBONS; k++)
        if (resident[k] == entry)
            return k;
    for (int k = 0; k < RIBBONS; k++) {
        bool keep = false;
        for (int i = 0; i < n; i++)
            if (resident[k] == wanted[i])
                keep = true;
        if (!keep)
            return k;
    }
    return -1;
}

static void ribbon_order(const int index[RIBBONS])
{
    int order[RIBBONS], n = 0;
    /* Hidden/unused images stay behind the visible cards. Preserve the
  * original far-to-near order and slot tie-break at selection crossings. */
    for (int k = 0; k < RIBBONS; k++)
        if (index[k] < 0 || abs(distance(index[k], phase, count)) / 1000 > 3)
            order[n++] = k;
    for (int threshold = 3; threshold >= 0; threshold--)
        for (int k = 0; k < RIBBONS; k++)
            if (index[k] >= 0 && abs(distance(index[k], phase, count)) / 1000 == threshold)
                order[n++] = k;
    /* Moving every image to the foreground invalidates the whole stage
  * even when the final order is identical. Only move changed siblings.
  * The FLUX watermark remains below the five ribbon objects. */
    int base = (int)lv_obj_get_child_count(stage) - RIBBONS;
    for (int i = 0; i < n; i++)
        lv_obj_move_to_index(ribbons[order[i]].obj, base + i);
}

static void redraw(void)
{
    draw_pending = false;
    if (!stage || page != HOME)
        return;
    int center = nearest(phase), wanted[RIBBONS], n = 0;
    const bool narrow = home_layout.narrow_portrait;
    int fit = MIN(fit256(), home_layout.stage.h * 256 / 140);
    /* Make room for the edges of the foreground ribbon and the two tilted
     * neighbours on narrow portrait screens. Keep the gesture pitch in design units. */
    if (narrow)
        fit = MIN(fit, home_layout.caption.w * 256 / 360);
    const int pitch = narrow ? 76 : FLUX_RIBBON_PITCH;
    const int stage_center = narrow ? home_layout.stage.h / 2
                                    : MIN(home_layout.stage.h / 2, 126 * fit / 256);
    for (int rel = -2; rel <= 2 && count; rel++) {
        int idx = ids[wrap(center + rel, count)];
        bool duplicate = false;
        for (int i = 0; i < n; i++)
            if (wanted[i] == idx)
                duplicate = true;
        if (!duplicate)
            wanted[n++] = idx;
    }
    for (int i = 0; i < n; i++) {
        int resident[RIBBONS];
        for (int k = 0; k < RIBBONS; k++)
            resident[k] = ribbons[k].entry;
        int slot = cache_slot(resident, wanted, n, wanted[i]);
        if (slot >= 0)
            bind_ribbon(slot, wanted[i]);
    }
    int index[RIBBONS];
    for (int k = 0; k < RIBBONS; k++) {
        index[k] = -1;
        lv_obj_t *o = ribbons[k].obj;
        for (int i = 0; i < count; i++)
            if (ids[i] == ribbons[k].entry)
                index[k] = i;
        int idx = index[k], d = idx < 0 ? 2400 : distance(idx, phase, count);
        int a = abs(d);
        int opacity = narrow ? 255 - a * 100 / 1000 - MAX(0, a - 1000) * 65 / 1000
                             : MAX(46, 255 - a * 97 / 1000);
        if (a >= 2400 || opacity <= 0 || !ribbons[k].art) {
            lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
        int shift = idx == selected[group] ? pull : 0;
        int zoom = MAX(174, 256 - a * 41 / 1000);
        int f = MAX(1, fit);
        int centered_x = (view_w - 320 * f / 256) / 2;
        /* The selected ribbon settles on the native pixel grid: its already
   * antialiased glyphs and icons must not get a second resampling pass.
   * Neighbours still fan out, and drag/settle motion remains continuous. */
        lv_image_set_rotation(o, wrap(CLAMP(d * (narrow ? 75 : 60) / 1000, -120, 120), 3600));
        if (f == 256) {
            lv_obj_set_pos(o, centered_x - 20 + a * 9 / 1000 + shift,
                           stage_center + d * pitch / 1000 - 70);
            lv_image_set_pivot(o, 180, 70);
            lv_image_set_scale(o, zoom);
        } else {
            int design_x = -20 + a * 9 / 1000 + shift;
            int offset_y = d * pitch / 1000;
            int sc = zoom * f / 256;
            if (sc < 1)
                sc = 1;
            lv_obj_set_pos(o, centered_x + design_x * f / 256 - 180 + 180 * f / 256,
                           stage_center + offset_y * f / 256 - 70);
            lv_image_set_pivot(o, 180, 70);
            lv_image_set_scale(o, (uint32_t)sc);
        }
        lv_obj_set_style_image_opa(o, opacity, 0);
    }
    ribbon_order(index);
    const int inset = MAX(2, as(3));
    const int knob_extra = home_layout.compact ? 0 : as(16);
    const int travel = MAX(0, home_layout.track.w - home_layout.track.h - knob_extra);
    lv_obj_set_x(handle, inset + MIN(travel, ax(pull)));
    last_draw = aster_os_uptime_ms();
    aster_ui_lvgl_request_frame();
}

static void settle(int target)
{
    selected[group] = wrap(nearest(target), count);
    from_phase = phase;
    target_phase = phase + distance(selected[group], phase, count);
    from_pull = pull;
    scroll_duration = FLUX_SNAP_MS;
    coasting = false;
    animation_ms = aster_os_uptime_ms();
    animating = motion && (target_phase != phase || pull != 0);
    caption();
    save();
    if (!motion) {
        phase = target_phase;
        pull = 0;
        draw_pending = true;
    }
}

static void release_scroll(uint64_t now)
{
    struct flux_scroll_plan p =
        flux_scroll_plan(phase, flux_velocity_release(&drag.track, now), count);
    if (!motion || !p.coast) {
        settle(phase);
        return;
    }
    from_phase = phase;
    target_phase = p.target;
    from_pull = pull;
    scroll_duration = p.duration;
    animation_ms = now;
    coasting = true;
    animating = true;
    selected[group] = wrap(nearest(phase), count);
    caption();
    save();
    aster_service_logf(3, "flux coast: speed=%d px/s travel=%d duration=%u ms", drag.track.speed,
                       target_phase - from_phase, scroll_duration);
}

static struct slider_axis_state slider_axes[2];

/* Large power controls must not turn a scrolling stroke into a click,
 * including at a scroll boundary where LVGL cannot move the container. */
struct power_button_stroke {
    lv_point_t origin;
    bool moved;
};
static struct power_button_stroke power_button_strokes[6];

static void power_button_guard(lv_event_t *event)
{
    lv_indev_t *indev = lv_indev_active();
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER)
        return;
    struct power_button_stroke *stroke = lv_event_get_user_data(event);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        lv_indev_get_point(indev, &stroke->origin);
        stroke->moved = false;
    } else if (code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) {
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        if (MAX(abs(point.x - stroke->origin.x), abs(point.y - stroke->origin.y)) >= MAX(8, as(6)))
            stroke->moved = true;
    } else if (code == LV_EVENT_PRESS_LOST)
        stroke->moved = true;
    else if (code == LV_EVENT_CLICKED && stroke->moved)
        lv_event_stop_processing(event);
}

static void slider_changed(lv_event_t *e)
{
    int kind = (int)(intptr_t)lv_event_get_user_data(e);
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        if (kind == 1)
            slider_stats.presses++;
        return;
    }
    int v = lv_slider_get_value(lv_event_get_target(e));
    if (kind == 1) {
        slider_stats.value = v;
        if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED)
            slider_stats.changes++;
    }
    if (kind == 0) {
        brightness = v;
        brightness_pending = v;
    } else
        volume_pending = v;
    lv_obj_t *l = lv_obj_get_user_data(lv_event_get_target(e));
    char value[16];
    snprintf(value, sizeof(value), "%d%%", v);
    aster_ui_update_label(l, value, aster_ui_metrics(view_w, view_h).body_font);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        save();
        if (kind == 1)
            volume_save = true;
        if (kind == 1)
            slider_stats.releases++;
    }
}

static int slider_card(int x, int y, const aster_ui_metrics_t *m, const char *name,
                       uint32_t color, int value, int kind)
{
    const int line = lv_font_get_line_height(aster_ui_font(m->body_font));
    const int height = 2 * m->gap + line + m->tap;
    lv_obj_t *card = aster_ui_container(body, (aster_ui_rect_t){x, y, m->content_w, height});
    lv_obj_set_style_bg_color(card, lv_color_hex(0x191f18), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, m->gap * 2, 0);
    aster_ui_control_label(card, name, m->content_w - 2 * m->gap, m->body_font, color);
    lv_obj_set_pos(lv_obj_get_child(card, 0), m->gap, m->gap);
    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", value);
    const int value_w = aster_ui_px(m->scale, 50);
    lv_obj_t *out = aster_ui_control_label(card, buf, value_w, m->body_font, DIM);
    lv_obj_set_pos(out, m->content_w - m->gap - value_w, m->gap);
    lv_obj_set_style_text_align(out, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_t *slider = lv_slider_create(card);
    const int track_h = aster_ui_px(m->scale, 10);
    const int inset = m->gap + (m->tap - track_h + 1) / 2;
    aster_ui_place(slider, (aster_ui_rect_t){inset, m->gap + line + (m->tap - track_h) / 2,
                                           m->content_w - 2 * inset, track_h});
    aster_ui_slider_prepare(slider, &slider_axes[kind], m, track_h);
    lv_slider_set_range(slider, kind == 0 ? 25 : 0, 100);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x394330), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(color), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, aster_ui_px(m->scale, 5), LV_PART_KNOB);
    lv_obj_set_user_data(slider, out);
    lv_obj_add_event_cb(slider, slider_changed, LV_EVENT_PRESSED, (void *)(intptr_t)kind);
    lv_obj_add_event_cb(slider, slider_changed, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)kind);
    lv_obj_add_event_cb(slider, slider_changed, LV_EVENT_RELEASED, (void *)(intptr_t)kind);
    return height + m->gap;
}

static void home_arrow(aster_ui_rect_t target, const aster_ui_metrics_t *m, int art, int action)
{
    lv_obj_t *button = aster_ui_action_button(body, target, m, NULL, BG, 0x252d22,
                                             FG, clicked, (void *)(intptr_t)action);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_center(icon(button, art, 0, 0, home_layout.narrow_portrait ? 20 : 13, 0x819b64));
}

static void empty_group(const aster_ui_metrics_t *m)
{
    const aster_ui_rect_t area = home_layout.stage;
    const int line = lv_font_get_line_height(aster_ui_font(m->title_font));
    const int art = 40 + m->gap;
    const int extra = area.h >= line + art ? art : 0;
    int top = area.y + (area.h - line - extra) / 2;
    if (extra)
        lv_obj_align(icon(body, ICON_BOX, 0, 0, 40, DIM), LV_ALIGN_TOP_MID, 0, top);
    lv_obj_t *label = aster_ui_control_label(body, "该分类暂无应用", home_layout.caption.w,
                                             m->title_font, FG);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, top + extra);

    /* Keep the usual launch target. The button owns both a tap and the
     * familiar rightward pull, including a release past its right edge. */
    lv_obj_t *back = aster_ui_action_button(body, home_layout.launch, m, "返回全部",
                                           ACCENT, 0xa7b58b, INK, clicked, (void *)(intptr_t)ACT_GROUP);
    lv_obj_set_style_radius(back, home_layout.launch.h / 2, 0);
    lv_obj_add_flag(back, LV_OBJ_FLAG_PRESS_LOCK);
}

static void build_home(int status_h)
{
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    ribbon_touch = home_layout.stage;
    ribbon_touch.y += status_h;
    launch_touch = home_layout.launch;
    launch_touch.y += status_h;
    launch_distance = MAX(36, home_layout.launch.w * 320 / view_w / 3);
    const bool narrow = home_layout.narrow_portrait;
    const int margin = home_layout.caption.x;
    const int tap = home_layout.launch.h;
    const int filter_w = MAX(tap, ax(53));
    const int filter_x = view_w - margin - filter_w;
    const int header_h = narrow ? home_layout.stage.y - m.gap : tap;
    const aster_ui_rect_t filter_rect = {filter_x, 0, filter_w, tap};
    filter_touch = filter_rect;
    filter_touch.y += status_h;
    lv_obj_t *title = text(body, "流光", 16, 0, 110, FG, 20, 320);
    lv_obj_t *filter = aster_ui_action_button(body, filter_rect,
        &m, NULL, BG, BG, DIM, clicked, (void *)(intptr_t)ACT_FILTERS);
    const int pill_h = MAX(24, as(25));
    lv_obj_t *pill = aster_ui_container(filter, (aster_ui_rect_t){0, 0, filter_w, pill_h});
    lv_obj_set_style_bg_color(pill, lv_color_hex(0x22261f), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pill, pill_h / 2, 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_border_color(pill, lv_color_hex(0x394330), 0);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(pill, LV_ALIGN_TOP_LEFT, 0, (header_h - pill_h) / (narrow ? 2 : 4));
    filter_label = text(pill, group_names[group], 0, 0, 53, DIM, 16, 200);
    lv_obj_set_width(filter_label, filter_w);
    lv_obj_set_style_text_align(filter_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(filter_label);

    if (narrow) {
        const int title_h = lv_font_get_line_height(lv_obj_get_style_text_font(title, 0));
        lv_obj_set_pos(title, margin, (header_h - title_h) / 2);
    }
    if (!count) {
        empty_group(&m);
        return;
    }
    position = text(body, "", 0, 0, 55, 0x91a184, 16, 128);
    lv_obj_set_style_text_align(position, LV_TEXT_ALIGN_RIGHT, 0);
    if (narrow) {
        const int counter_w = 64;
        const int position_h = lv_font_get_line_height(lv_obj_get_style_text_font(position, 0));
        lv_obj_set_width(position, counter_w);
        lv_obj_set_pos(position, filter_x - m.gap - counter_w, (header_h - position_h) / 2);
    } else {
        lv_obj_set_pos(position, view_w - margin - ax(55), home_layout.stage.y - MAX(15, as(17)));
    }
    if (!home_layout.compact) {
        lv_obj_t *subtitle = text(body, "上下拨动浏览", 17, 0, 190, 0x91a184, 16, 144);
        lv_obj_set_y(subtitle, home_layout.stage.y - MAX(15, as(17)));
    }

    stage = aster_ui_container(body, home_layout.stage);
    lv_obj_remove_flag(stage, LV_OBJ_FLAG_CLICKABLE);
    text(stage, "FLUX", 18, 3, 130, 0x24202c, 20, 600);
    for (int k = 0; k < RIBBONS; k++) {
        ribbons[k].entry = -1;
        ribbons[k].obj = lv_image_create(stage);
        lv_obj_clear_flag(ribbons[k].obj, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(ribbons[k].obj, 0, 0);
        lv_image_set_antialias(ribbons[k].obj, true);
    }
    const int dot = MAX(3, as(4));
    const int rail_y = home_layout.stage.y + home_layout.stage.h / 2;
    lv_obj_set_pos(box(body, 4, 0, 4, 13, ACCENT, 2), dot, rail_y - ay(7));
    lv_obj_set_pos(box(body, 312, 0, 4, 4, ACCENT, 2), view_w - 3 * dot, rail_y);
    description = text(body, "", 0, 0, 286, 0xa0ac91, 16, 160);
    lv_obj_set_width(description, home_layout.caption.w);
    lv_obj_set_pos(description, home_layout.caption.x, home_layout.caption.y);

    const int track_h = home_layout.track.h;
    lv_obj_t *track = aster_ui_container(body, home_layout.track);
    lv_obj_set_style_bg_color(track, lv_color_hex(0x24291d), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(track, track_h / 2, 0);
    lv_obj_set_style_border_width(track, 1, 0);
    lv_obj_set_style_border_color(track, lv_color_hex(0x4b5934), 0);
    const int inset = MAX(2, as(3));
    const int knob_h = track_h - 2 * inset, knob_w = knob_h + (home_layout.compact ? 0 : as(16));
    const int right_space = home_layout.compact ? m.gap : 3 * m.gap;
    int label_w = home_layout.track.w - knob_w - right_space - m.gap;
    if (!home_layout.compact) {
        lv_obj_t *line = aster_ui_container(track,
            (aster_ui_rect_t){knob_w + m.gap, track_h / 2, label_w, MAX(1, as(1))});
        lv_obj_set_style_bg_color(line, lv_color_hex(0x485335), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_align(icon(track, ICON_ARROW, 0, 0, 15, DIM), LV_ALIGN_RIGHT_MID, -m.gap, 0);
    }
    pull_label = text(track, "", 0, 0, 178, 0xa9bb8b, 16, 180);
    lv_obj_set_width(pull_label, label_w);
    lv_obj_set_style_text_align(pull_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(pull_label, LV_ALIGN_RIGHT_MID, -right_space, 0);
    handle = aster_ui_container(track, (aster_ui_rect_t){inset, inset, knob_w, knob_h});
    lv_obj_set_style_bg_color(handle, lv_color_hex(ACCENT), 0);
    lv_obj_set_style_bg_opa(handle, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(handle, knob_h / 2, 0);
    lv_obj_center(icon(handle, ICON_RIGHT, 0, 0, 18, 0x334121));
    home_arrow(home_layout.previous, &m, ICON_LEFT, ACT_PREV);
    home_arrow(home_layout.next, &m, ICON_RIGHT, ACT_NEXT);
    caption();
    redraw();
}

static lv_obj_t *page_list(const char *title, const aster_ui_metrics_t *m)
{
    const int x = (view_w - m->content_w) / 2;
    const int y = m->tap + m->gap;
    aster_ui_page_title(body, (aster_ui_rect_t){x, 0, m->content_w, m->tap}, m, title, FG);
    return aster_ui_scroll_column(body, (aster_ui_rect_t){x, y, m->content_w,
                                          view_h - aster_ui_launcher_status_height(view_w, view_h) - y - m->gap}, m->gap);
}

static void build_filters(void)
{
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    lv_obj_t *list = page_list("浏览范围", &m);
    for (int g = 0; g < 4; g++) {
        int n = 0;
        for (int j = 0; j < entry_n; j++)
            if (!g || entries[j].group == g)
                n++;
        char title[64];
        snprintf(title, sizeof(title), "%s%s  ·  %d", g == group ? "• " : "", group_names[g], n);
        aster_ui_action_button(list, (aster_ui_rect_t){0, 0, m.content_w, m.tap}, &m, title,
                              group_colors[g], 0xa7b58b, 0x253223, clicked,
                              (void *)(intptr_t)(ACT_GROUP + g));
    }
}

static void build_mixer(void)
{
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    const int x = (view_w - m.content_w) / 2;
    const int line = lv_font_get_line_height(aster_ui_font(m.body_font));
    lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    aster_ui_page_title(body, (aster_ui_rect_t){x, 0, m.content_w, m.tap}, &m, "设备控制", FG);
    enum { WIFI_CARD, BT_CARD, QUIET_CARD };
    const bool available[] = {
#if defined(__ZEPHYR__) && !defined(CONFIG_ASTER_WIFI)
        false,
#else
        true,
#endif
        aster_bluetooth_settings_available(), true,
    };
    const char *labels[] = {"Wi-Fi", "蓝牙", "静谧"};
    const char *statuses[] = {"读取状态", "设备连接", quiet ? "已开启" : "已关闭"};
    const int acts[] = {ACT_WIFI, ACT_BT, ACT_QUIET};
    const int marks[] = {ICON_WIFI, ICON_BT, ICON_MOON};
    int columns = 1 + available[WIFI_CARD] + available[BT_CARD];
    const int cell = (m.content_w - (columns - 1) * m.gap) / columns;
    const int mark_h = MAX(16, as(20));
    const int row_height = MAX(m.tap, mark_h + 2 * line + 3 * m.gap);
    int y = m.tap + m.gap, start = x;
    for (int i = WIFI_CARD; i <= QUIET_CARD; i++) {
        if (!available[i])
            continue;
        uint32_t bg = i == QUIET_CARD && quiet ? ACCENT : 0x252d22;
        uint32_t fg = bg == ACCENT ? 0x394b20 : FG;
        lv_obj_t *card = aster_ui_action_button(body, (aster_ui_rect_t){start, y, cell, row_height},
                               &m, NULL, bg, 0x394330, fg, clicked, (void *)(intptr_t)acts[i]);
        lv_obj_t *mark = icon(card, marks[i], 0, 0, 20, bg == ACCENT ? fg : DIM);
        lv_obj_set_pos(mark, m.gap, m.gap);
        lv_obj_t *label = aster_ui_control_label(card, labels[i], cell - 2 * m.gap, m.body_font, fg);
        lv_obj_set_pos(label, m.gap, mark_h + 2 * m.gap);
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_t *state = aster_ui_control_label(card, statuses[i], cell - 2 * m.gap,
                                               m.body_font, bg == ACCENT ? 0x394b20 : DIM);
        lv_label_set_long_mode(state, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_pos(state, m.gap, mark_h + 2 * m.gap + line);
        if (i == WIFI_CARD)
            wifi_state = state;
        start += cell + m.gap;
    }
    y += row_height + m.gap;
    y += slider_card(x, y, &m, "屏幕亮度", ACCENT, brightness, 0);
    const int volume = volume_pending >= 0 ? volume_pending : aster_device_audio_get_volume();
    y += slider_card(x, y, &m, "输出音量", 0xffb8a5, MAX(0, volume), 1);
    aster_ui_action_button(body, (aster_ui_rect_t){x, y, m.content_w, m.tap}, &m, "设备信息",
                           0x252d22, 0x394330, FG, clicked, (void *)(intptr_t)ACT_SYSTEM);
    y += m.tap + m.gap;
#if defined(CONFIG_ASTER_TOUCH_CALIBRATION)
    if (aster_device_input_touch_available()) {
        aster_ui_action_button(body, (aster_ui_rect_t){x, y, m.content_w, m.tap}, &m, "触摸校准",
                               0x252d22, 0x394330, FG, clicked, (void *)(intptr_t)ACT_TOUCH_CAL);
        y += m.tap + m.gap;
    }
#endif
    aster_power_caps_t power = {0};
    (void)aster_power_caps(&power);
    if (power.battery) {
        power_label = aster_ui_control_label(body, "正在读取电池状态", m.content_w, m.body_font, DIM);
        lv_obj_set_pos(power_label, x, y);
        y += line + m.gap;
    }
    const uint32_t modes[] = {ASTER_POWER_SCREEN_OFF, ASTER_POWER_SCREEN_OFF, ASTER_POWER_LIGHT_SLEEP,
                             ASTER_POWER_RESTART, ASTER_POWER_SHUTDOWN, ASTER_POWER_USB_STORAGE};
    const int actions[] = {ACT_TIMEOUT, ACT_SCREEN_OFF, ACT_SLEEP, ACT_RESTART, ACT_SHUTDOWN, ACT_USB_STORAGE};
    char timeout[64];
    snprintf(timeout, sizeof(timeout), "自动熄屏   %s", screen_timeout_names[timeout_index]);
    const char *titles[] = {timeout, "立即熄屏", "浅休眠", "重新启动", "关机", "USB 读卡器"};
    for (unsigned i = 0; i < ARRAY_SIZE(modes); i++) {
        if (!(power.modes & modes[i]))
            continue;
        lv_obj_t *control = aster_ui_action_button(body, (aster_ui_rect_t){x, y, m.content_w, m.tap},
                       &m, titles[i], 0x252d22, 0x394330, FG, clicked, (void *)(intptr_t)actions[i]);
        y += m.tap + m.gap;
        if (actions[i] == ACT_TIMEOUT)
            timeout_button = control;
        lv_obj_add_flag(control, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(control, power_button_guard, LV_EVENT_ALL | LV_EVENT_PREPROCESS,
                            &power_button_strokes[i]);
        if (actions[i] == ACT_SCREEN_OFF) {
            const uint32_t touch_and_key = ASTER_WAKE_TOUCH | ASTER_WAKE_KEY;
            const char *hint = (power.screen_wake & touch_and_key) == touch_and_key ? "轻触屏幕或按设备按键唤醒"
                : power.screen_wake & ASTER_WAKE_TOUCH ? "轻触屏幕唤醒" : "按设备按键唤醒";
            lv_obj_t *message = aster_ui_control_label(body, hint, m.content_w, m.body_font, DIM);
            lv_obj_set_pos(message, x, y);
            y += lv_font_get_line_height(aster_ui_font(m.body_font)) * 2 + m.gap;
        }
    }
}

static void build_files(void)
{
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    lv_obj_t *list = page_list("SD 卡概览", &m);
    aster_ui_control_label(list, aster_service_storage_mounted() ? "SD 卡 /SD:" : "SD 卡未挂载",
                            m.content_w, m.body_font, DIM);
    aster_os_dir_t d;
    aster_os_dir_init(&d);
    int row = 0;
    if (!aster_os_dir_open(&d, "/SD:")) {
        aster_os_entry_t ent;
        while (row < 24 && !aster_os_dir_read(&d, &ent) && ent.name[0]) {
            char line[sizeof(ent.name) + 16];
            snprintf(line, sizeof(line), "%s  %s", ent.type == ASTER_OS_DIRECTORY ? "+" : "·", ent.name);
            lv_obj_t *name = aster_ui_control_label(list, line, m.content_w, m.body_font, FG);
            lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
            row++;
        }
        aster_os_dir_close(&d);
    }
    if (!row)
        aster_ui_control_label(list, "没有可读取的文件。", m.content_w, m.body_font, DIM);
}

static void system_memory_refresh(void)
{
    if (!system_memory_label)
        return;
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    char info[240];
    aster_os_heap_stats_t internal = {0}, external = {0};
    const bool internal_available = !aster_os_heap_stats(ASTER_OS_MEM_INTERNAL, &internal);
    const size_t internal_used = internal.total_bytes - MIN(internal.free_bytes, internal.total_bytes);
    if (!aster_os_heap_stats(ASTER_OS_MEM_EXTERNAL, &external)) {
        const size_t external_used = external.total_bytes - MIN(external.free_bytes, external.total_bytes);
        snprintf(info, sizeof(info),
                 "片内堆  %u / %u KiB\nPSRAM 堆  %u / %u KiB\n"
                 "PSRAM 空闲  %u KiB\n最大连续空闲块  %u KiB",
                 (unsigned)(internal_used / 1024), (unsigned)(internal.total_bytes / 1024),
                 (unsigned)(external_used / 1024), (unsigned)(external.total_bytes / 1024),
                 (unsigned)(external.free_bytes / 1024), (unsigned)(external.largest_free_block / 1024));
    } else {
        aster_system_info_t profile = {0};
        (void)aster_service_system_info(&profile);
        if (internal_available)
            snprintf(info, sizeof(info), "内核堆  %u / %u KiB\nPSRAM 容量  %u KiB",
                     (unsigned)(internal_used / 1024), (unsigned)(internal.total_bytes / 1024),
                     (unsigned)(profile.ram_external / 1024));
        else
            snprintf(info, sizeof(info), "PSRAM 容量  %u KiB", (unsigned)(profile.ram_external / 1024));
    }
    aster_ui_update_label(system_memory_label, info, m.body_font);
    system_memory_sample = aster_os_uptime_ms();
}

static void build_system(void)
{
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    lv_obj_t *list = page_list("设备信息", &m);
    aster_system_info_t profile = {0};
    (void)aster_service_system_info(&profile);
    const char *version = "开发版", *date = __DATE__, *time = __TIME__;
#if defined(ASTER_SYSTEM_ESP_IDF)
    const esp_app_desc_t *desc = esp_app_get_description();
    version = desc->version;
    date = desc->date;
    time = desc->time;
#elif defined(ASTER_BUILD_VERSION)
    version = ASTER_BUILD_VERSION;
#endif
    aster_ui_control_label(list, "内存占用", m.content_w, m.body_font, ACCENT);
    system_memory_label = aster_ui_control_label(list, "", m.content_w, m.body_font, FG);
    system_memory_refresh();
    aster_ui_control_label(list, "系统", m.content_w, m.body_font, ACCENT);
    char info[192];
    snprintf(info, sizeof(info),
        "系统版本  %s\n编译时间  %s %s\n设备  %s\nABI  %u.%u.%u",
        version, date, time, profile.board,
        (unsigned)(profile.abi_version >> 16), (unsigned)((profile.abi_version >> 8) & 255),
        (unsigned)(profile.abi_version & 255));
    aster_ui_control_label(list, info, m.content_w, m.body_font, FG);
    aster_ui_control_label(list, "系统更新 · 功能预留", m.content_w, m.body_font, DIM);
}

static void show_page(int next)
{
    ribbon_cache_clear();
    font_refresh_pending = false;
    /* Desktop pages share one cache owner; keep hot glyphs until APP entry. */
    if (next != HOME) {
        animating = false;
        coasting = false;
        phase = selected[group] * 1000;
        pull = 0;
    }
    for (int i = 0; i < RIBBONS; i++) {
        ribbons[i].obj = NULL;
        ribbons[i].entry = -1;
    }
    if (body)
        lv_obj_delete(body);
    for (int i = 0; i < RIBBONS; i++)
        release_ribbon(i);
    stage = description = position = pull_label = handle = filter_label = wifi_state = clock_value =
        clock_date = power_label = timeout_button = NULL;
    system_memory_label = NULL;
    page = next;
    int status_h = aster_ui_launcher_status_height(view_w, view_h);
    if (next == HOME) {
        const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
        const int line = lv_font_get_line_height(aster_ui_font(m.body_font));
        home_layout = aster_ui_launcher_home(view_w, view_h, status_h, line);
        status_h = home_layout.status_h;
    }
    lv_obj_t *brand = lv_obj_get_child(root, 0);
    lv_obj_set_height(brand, status_h);
    lv_obj_set_height(lv_obj_get_parent(battery_label), status_h);
    body = box(root, 0, 0, 320, 480, next == HOME ? BG : 0x181b18, 0);
    lv_obj_set_y(body, status_h);
    lv_obj_set_height(body, view_h - status_h);
    /* Top bar is independent of page destruction. */
    lv_obj_t *name = lv_obj_get_child(brand, 0), *mark = lv_obj_get_child(brand, 1);
    if (next == HOME) {
        lv_obj_add_flag(back_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(name, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(mark, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(back_button, LV_OBJ_FLAG_HIDDEN);
        /* The hit area can extend below the compact visual header. Keep
         * the sibling above the current page so that area is reachable. */
        lv_obj_move_foreground(back_button);
        lv_obj_add_flag(name, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
    }
    if (next == HOME) {
        build_home(status_h);
        warm_reset();
    } else if (next == FILTERS)
        build_filters();
    else if (next == MIXER)
        build_mixer();
    else if (next == FILES)
        build_files();
    else if (next == SYSTEM)
        build_system();
    else {
        const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
        lv_obj_t *list = page_list("时钟", &m);
        clock_value = aster_ui_control_label(list, "--:--", m.content_w, MIN(48, m.title_font * 2), FG);
        clock_date = aster_ui_control_label(list, "", m.content_w, m.body_font, DIM);
        lv_obj_set_style_text_align(clock_value, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_align(clock_date, LV_TEXT_ALIGN_CENTER, 0);
    }
    clock_sec = UINT64_MAX;
    lv_obj_invalidate(root);
}

static const char *launch_error(int err)
{
    switch (err) {
    case ASTER_EABI:
        return "版本不支持，请更新应用";
    case ASTER_ENOTSUP:
        return "设备不支持，换个版本";
    case ASTER_EBUSY:
        return "系统忙，请稍后重试";
    case ASTER_ENOMEM:
        return "内存不足，稍后重试";
    case ASTER_ESTATE:
        return "系统未就绪，稍后重试";
    case ASTER_ENOENT:
        return "应用不存在，请重新安装";
    case ASTER_EIO:
        return "请检查存储卡后重试";
    case ASTER_EPERM:
        return "应用权限不足";
    case ASTER_ETIMEDOUT:
        return "应用无响应，已停止";
    case ASTER_ESIGN:
    case ASTER_EUNSIGNED:
        return "应用签名无效，请重装";
    case ASTER_ECORRUPT:
        return "应用异常，已停止";
    default:
        return "启动失败，请重试";
    }
}

static void open_current(void)
{
    entry_t *e = current();
    if (!e)
        return;
    if (e->builtin) {
        prior_page = HOME;
        show_page(e->builtin);
        return;
    }
    int err = aster_service_app_start(e->id);
    aster_service_logf(3, "flux: launch %s -> %d", e->id, err);
    if (err) {
        launching = false;
        pull = 0;
        notify(launch_error(err));
        redraw();
    }
}

static void removal_prompt(int decision)
{
    if (modal)
        lv_obj_delete(modal);
    modal = box(root, 0, 0, 320, 480, 0x000000, 0);
    lv_obj_set_style_bg_opa(modal, LV_OPA_70, 0);
    lv_obj_add_flag(modal, LV_OBJ_FLAG_CLICKABLE);
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    const bool choose = decision == ACT_NONE;
    const bool clear = decision == ACT_CLEAR;
    const char *title = choose ? "管理应用" : clear ? "仅清除数据？" : "卸载并清除数据？";
    const char *message = choose ? "仅卸载保留存档和设置。共享文件不变。"
                          : clear ? "应用保留。存档、设置和缓存将永久删除。"
                                  : "应用、存档、设置和缓存将永久删除。";
    lv_obj_t *card = aster_ui_confirm_card(modal, view_w, view_h, choose, title,
                                           remove_name, message, 0x242a20, FG, DIM, ACCENT);
    lv_obj_update_layout(card);
    const aster_ui_rect_t left = aster_ui_confirm_action(card, &m, false);
    const aster_ui_rect_t right = aster_ui_confirm_action(card, &m, true);
    if (choose) {
        aster_ui_rect_t a = left, b = right;
        a.y -= m.tap + m.gap;
        b.y -= m.tap + m.gap;
        aster_ui_action_button(card, a, &m, "清除数据…", 0x343e2b, 0x526140, FG,
                              clicked, (void *)(intptr_t)ACT_ASK_CLEAR);
        aster_ui_action_button(card, b, &m, "卸载并清除", 0x343e2b, 0x526140, FG,
                              clicked, (void *)(intptr_t)ACT_ASK_PURGE);
    }
    aster_ui_action_button(card, left, &m, "取消",
                          0x343e2b, 0x526140, FG, clicked, (void *)(intptr_t)ACT_CANCEL);
    aster_ui_action_button(card, right, &m, choose ? "仅卸载" : clear ? "确认清除" : "确认卸载",
                          0x5d3933, 0x714840, FG, clicked,
                          (void *)(intptr_t)(choose ? ACT_UNINSTALL : decision));
}

static void removal(void)
{
    entry_t *e = current();
    if (!e || e->builtin)
        return;
    aster_service_app_t app;
    if (dirty || !aster_service_app_find(e->id, &app) || !app.generation) {
        notify("应用已变更，请重试");
        return;
    }
    snprintf(remove_id, sizeof(remove_id), "%s", app.id);
    snprintf(remove_name, sizeof(remove_name), "%s", app.name);
    remove_generation = app.generation;
    removal_prompt(ACT_NONE);
    aster_service_logf(3, "flux: uninstall prompt %s", remove_id);
}

static int ribbon_hit(int x, int y)
{
    int found = -1, best = INT32_MAX;
    for (int k = 0; k < RIBBONS; k++) {
        lv_obj_t *o = ribbons[k].obj;
        if (!o || !ribbons[k].art || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN))
            continue;
        lv_area_t area;
        lv_obj_get_coords(o, &area);
        int bw = ribbons[k].art->header.w, bh = ribbons[k].art->header.h;
        lv_point_t p = {x - area.x1, y - area.y1}, pivot = {bw / 2, bh / 2};
        int zx = lv_image_get_scale_x(o), zy = lv_image_get_scale_y(o);
        if (zx < 1 || zy < 1)
            continue;
        lv_point_transform(&p, -lv_image_get_rotation(o), 65536 / zx, 65536 / zy, &pivot, false);
        if (p.x < 0 || p.x >= bw || p.y < 0 || p.y >= bh)
            continue;
        for (int i = 0; i < count; i++)
            if (ids[i] == ribbons[k].entry) {
                int d = abs(distance(i, phase, count));
                if (d < best) {
                    best = d;
                    found = i;
                }
            }
    }
    return found;
}

/* Reuse the physical edge thresholds: top pull opens the mixer; bottom
 * pull closes it. Slider strokes start outside the bottom band. Claiming a
 * pull suppresses widget clicks; the launcher never maps it to APP exit. */
static bool header_touch(const aster_touch_evt_t *raw)
{
    bool pressed = raw->action != ASTER_TOUCH_UP;
    bool enabled = visible && !modal && !aster_wifi_settings_is_open() &&
                   !aster_bluetooth_settings_is_open() && !aster_qpanel_is_open() && !launching;
    uint32_t allow = page == MIXER ? 0 : ASTER_GEST_ALLOW_PANEL;
    aster_gest_t g = aster_gesture_feed(raw->x, raw->y, pressed, enabled ? allow : 0, view_h);
    if (!enabled || (page == MIXER ? g != ASTER_GEST_PANEL_UP : g != ASTER_GEST_PANEL_DOWN))
        return false;
    aster_ui_lvgl_pointer(raw->x, raw->y, pressed);
    lv_indev_wait_release(aster_ui_lvgl_indev());
    memset(&drag, 0, sizeof(drag));
    action = ACT_MIXER;
    return true;
}

static void touch(const aster_touch_evt_t *raw)
{
#if defined(CONFIG_ASTER_TOUCH_CALIBRATION)
    if (aster_touch_cal_ui_feed(raw))
        return;
#endif
    if (header_touch(raw))
        return;
    aster_touch_evt_t mapped = *raw;
    to_design(&mapped.x, &mapped.y);
    const aster_touch_evt_t *e = &mapped;
    bool pressed = e->action != ASTER_TOUCH_UP;
    bool owned = visible && page == HOME && !modal && !aster_wifi_settings_is_open() &&
                 !aster_bluetooth_settings_is_open();
    if (e->action == ASTER_TOUCH_DOWN) {
        memset(&drag, 0, sizeof(drag));
        const bool on_launch = aster_ui_contains(launch_touch, raw->x, raw->y);
        const bool on_ribbon = aster_ui_contains(ribbon_touch, raw->x, raw->y) &&
                               !aster_ui_contains(filter_touch, raw->x, raw->y);
        if (owned && count && (on_launch || on_ribbon)) {
            aster_ui_lvgl_pointer(raw->x, raw->y, false);
            drag.down = true;
            drag.handle = on_launch;
            drag.x = e->x;
            drag.y = e->y;
            drag.hit = drag.handle ? -1 : ribbon_hit(raw->x, raw->y);
            drag.stopped = animating && !drag.handle;
            drag.base = phase;
            drag.started = aster_os_uptime_ms();
            animating = false;
            coasting = false;
            selected[group] = wrap(nearest(phase), count);
            caption();
            flux_velocity_reset(&drag.track, e->y, drag.started);
        }
    }
    if (!drag.down) {
        aster_ui_lvgl_pointer(raw->x, raw->y, pressed);
        /* Consume every mixer input edge before the next sample overwrites the
   * platform pointer snapshot. Otherwise a fast/batched stroke can lose its
   * real DOWN position and appear to LVGL as a track tap on release. */
        lv_indev_t *indev = aster_ui_lvgl_indev();
        if (indev)
            lv_indev_read(indev);
        return;
    }
    int dx = (int)e->x - drag.x, dy = (int)e->y - drag.y;
    if (!drag.axis && dx * dx + dy * dy > 36) {
        drag.axis = drag.handle ? 1 : abs(dy) >= 6 ? 2 : 3;
        drag.moved = true;
    }
    /* Horizontal jitter on a card cannot claim the launch gesture. */
    if (!drag.handle && drag.axis == 3 && abs(dy) >= 6)
        drag.axis = 2;
    if (!drag.blocked) {
        if (drag.axis == 2) {
            flux_velocity_sample(&drag.track, e->y, aster_os_uptime_ms());
            phase = drag.base - dy * 1000 / FLUX_RIBBON_PITCH;
            {
                int sel = wrap(nearest(phase), count);
                if (sel != selected[group]) {
                    selected[group] = sel;
                    caption();
                }
            }
            draw_pending = true;
        } else if (drag.axis == 1 && pressed) {
            pull = CLAMP(dx, 0, 240);
            draw_pending = true;
        }
    }
    if (!pressed) {
        if (!drag.blocked) {
            if (drag.axis == 2) {
                release_scroll(aster_os_uptime_ms());
            } else if (drag.handle && drag.axis == 1 && dx > launch_distance && abs(dy) < 24) {
                launching = true;
                animation_ms = aster_os_uptime_ms();
                from_pull = pull;
            } else if (drag.moved || drag.stopped)
                settle(nearest(phase) * 1000);
            else if (aster_os_uptime_ms() - drag.started > 300)
                settle(nearest(phase) * 1000);
            else if (drag.handle)
                action = ACT_OPEN;
            else {
                if (drag.hit >= 0 && ribbon_hit(raw->x, raw->y) == drag.hit) {
                    if (drag.hit == selected[group])
                        action = ACT_OPEN;
                    else
                        settle(drag.hit * 1000);
                }
            }
        }
        drag.down = false;
    }
}

/* Geometry, rather than a font glyph: consistent even before SD fonts are
 * ready, with a real charge-level fill and a separate charging indicator. */
static void battery_graphic_update(const aster_power_battery_t *battery)
{
    if (!battery_body)
        return;
    bool present = battery && (battery->flags & ASTER_POWER_BATTERY_PRESENT);
    if (!present) {
        lv_obj_add_flag(battery_body, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(battery_terminal, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(battery_body, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(battery_terminal, LV_OBJ_FLAG_HIDDEN);
    bool valid = battery->flags & ASTER_POWER_PERCENT_VALID;
    bool charging = battery->flags & ASTER_POWER_CHARGING;
    uint32_t color = charging ? ACCENT : valid && battery->percent <= 15 ? 0xff927f : DIM;
    lv_obj_set_style_border_color(battery_body, lv_color_hex(color), 0);
    lv_obj_set_style_bg_color(battery_terminal, lv_color_hex(color), 0);
    lv_obj_set_style_bg_color(battery_fill, lv_color_hex(color), 0);
    if (valid && battery->percent) {
        lv_obj_set_width(battery_fill, MAX(1, ax(14) * (int)battery->percent / 100));
        lv_obj_remove_flag(battery_fill, LV_OBJ_FLAG_HIDDEN);
    } else
        lv_obj_add_flag(battery_fill, LV_OBJ_FLAG_HIDDEN);
    if (charging != battery_charging) {
        battery_charging = charging;
        lv_obj_invalidate(battery_body);
    }
}

static void battery_graphic_draw(lv_event_t *event)
{
    if (!battery_charging)
        return;
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(event), &a);
    const int x[] = {11, 7, 11, 7}, y[] = {1, 6, 6, 10};
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = lv_color_hex(0xffa347);
    line.width = MAX(1, as(2));
    for (unsigned i = 1; i < 4; i++) {
        line.p1 = (lv_point_precise_t){a.x1 + ax(x[i - 1]), a.y1 + ay(y[i - 1])};
        line.p2 = (lv_point_precise_t){a.x1 + ax(x[i]), a.y1 + ay(y[i])};
        lv_draw_line(lv_event_get_layer(event), &line);
    }
}

static void battery_graphic_create(lv_obj_t *group)
{
    lv_obj_t *graphic = box(group, 0, 0, 20, 13, BG, 0);
    lv_obj_align(graphic, LV_ALIGN_RIGHT_MID, 0, 0);
    battery_body = box(graphic, 0, 0, 18, 13, BG, 2);
    lv_obj_set_style_border_width(battery_body, MAX(1, as(1)), 0);
    lv_obj_set_style_border_opa(battery_body, LV_OPA_COVER, 0);
    battery_fill = box(battery_body, 1, 1, 14, 9, DIM, 1);
    battery_terminal = box(graphic, 18, 4, 2, 5, DIM, 1);
    battery_charging = false;
    lv_obj_add_event_cb(battery_body, battery_graphic_draw, LV_EVENT_DRAW_POST, NULL);
    battery_graphic_update(NULL);
}

static void tick_clock(void)
{
    uint64_t sec = aster_os_uptime_ms() / 1000;
    if (sec == clock_sec)
        return;
    clock_sec = sec;
    aster_time_info_t t = {0};
    char value[48];
    if (!aster_os_wall_clock(&t))
        snprintf(value, sizeof(value), "%02u:%02u", (unsigned)t.hour, (unsigned)t.minute);
    else
        snprintf(value, sizeof(value), "--:--");
    set_text(bar_time, value);
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    aster_ui_update_label(clock_value, value, MIN(48, m.title_font * 2));
    snprintf(value, sizeof(value), "%04d-%02u-%02u%s", (int)t.year, (unsigned)t.month,
             (unsigned)t.day, (t.flags & ASTER_TIME_FLAG_SYNCED) ? "" : " · 默认时间");
    aster_ui_update_label(clock_date, value, m.body_font);
    aster_power_battery_t battery;
    if (!aster_power_battery(&battery)) {
        char short_text[24], long_text[80];
        if (battery.flags & ASTER_POWER_PERCENT_VALID) {
            snprintf(short_text, sizeof(short_text), "%u%%", (unsigned)battery.percent);
            snprintf(long_text, sizeof(long_text), "电量 %u%% · %s", (unsigned)battery.percent,
                     battery.flags & ASTER_POWER_CHARGING           ? "正在充电"
                     : battery.flags & ASTER_POWER_EXTERNAL_PRESENT ? "外部供电"
                                                                    : "电池供电");
        } else {
            snprintf(short_text, sizeof(short_text), "%s",
                     battery.flags & ASTER_POWER_EXTERNAL_PRESENT ? "USB" : "--");
            snprintf(long_text, sizeof(long_text), "%s",
                     battery.flags & ASTER_POWER_BATTERY_PRESENT ? "电池电量暂不可用"
                     : battery.flags & ASTER_POWER_EXTERNAL_PRESENT ? "USB 供电 · 未检测到电池"
                                                                    : "未检测到电池");
        }
        battery_graphic_update(&battery);
        set_text(battery_label, short_text);
        aster_ui_update_label(power_label, long_text, aster_ui_metrics(view_w, view_h).body_font);
    } else {
        battery_graphic_update(NULL);
        set_text(battery_label, "");
        aster_ui_update_label(power_label, "设备未提供电池状态",
                              aster_ui_metrics(view_w, view_h).body_font);
    }
    if (wifi_state) {
        aster_wifi_status_t s = {0};
        int err = aster_device_wifi_status(&s);
        aster_ui_update_label(wifi_state, err || !s.ip[0] ? "未连接" : "已连接", aster_ui_metrics(view_w, view_h).body_font);
    }
}

static void palette(aster_qpanel_palette_t *p)
{
    *p = (aster_qpanel_palette_t){
        .bg = 0x181b18, .fg = FG, .dim = DIM, .surface = 0x252d22, .accent = ACCENT};
}

static const aster_qpanel_theme_ops_t theme = {.palette = palette};

int aster_launcher_init(void)
{
    if (initialized)
        return 0;
    initialized = true;
#if defined(CONFIG_ASTER_TOUCH_CALIBRATION)
    aster_touch_cal_load();
#endif
    aster_power_default_init();
    aster_power_seal();
    size_t timeout_bytes = 0;
    uint8_t saved_timeout = 0;
    if (!aster_service_kv_get(KV_ID, "screen-timeout", &saved_timeout, 1, &timeout_bytes) &&
        timeout_bytes == 1 && saved_timeout < ARRAY_SIZE(screen_timeouts))
        timeout_index = saved_timeout;
    aster_power_idle_init(&power_idle, aster_os_uptime_ms(), screen_timeouts[timeout_index], 230);
    aster_touch_ui_reset(&launcher_touch_ui);
    for (size_t face = 0; face < ARRAY_SIZE(flux_icon_sizes); face++)
        for (size_t i = 0; i < ARRAY_SIZE(chrome[face]); i++) {
            unsigned px = flux_icon_sizes[face];
            chrome[face][i] = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC,
                                                          .cf = LV_COLOR_FORMAT_A8,
                                                          .w = px,
                                                          .h = px,
                                                          .stride = px},
                                               .data_size = px * px,
                                               .data = flux_icon_data[face][i]};
        }
    for (int i = 0; i < RIBBONS; i++)
        ribbons[i].entry = -1;
    aster_service_registry_callback(aster_launcher_on_registry_change);
    aster_qpanel_bind_theme(&theme);
    uint8_t s[8];
    size_t n = 0;
    if (!aster_service_kv_get(KV_ID, "state", s, sizeof(s), &n) && n == sizeof(s)) {
        group = MIN(s[0], 3);
        for (int i = 0; i < 4; i++)
            selected[i] = s[i + 1];
        brightness = CLAMP(s[5], 25, 100);
        motion = s[6] != 0;
        quiet = s[7] != 0;
    }
    power_idle.brightness = (uint8_t)(brightness * 255 / 100);
    return 0;
}

void aster_launcher_show(void)
{
    if (visible || !aster_ui_lvgl_screen())
        return;
    aster_launcher_init();
    aster_touch_ui_reset(&launcher_touch_ui);
    aster_qpanel_force_close();
    aster_gesture_reset();
    if (aster_device_display_orientation_get() != ASTER_ORIENT_PORTRAIT)
        (void)aster_device_display_orientation_set(ASTER_ORIENT_PORTRAIT);
    aster_ui_lvgl_resync_window();
    view_w = (int)aster_ui_lvgl_width();
    view_h = (int)aster_ui_lvgl_height();
    if (view_w < 1)
        view_w = 320;
    if (view_h < 1)
        view_h = 480;
    aster_ui_fonts_prepare(view_w, view_h, "流光");
    lv_obj_clean(aster_ui_lvgl_screen());
    aster_ui_lvgl_pointer(0, 0, 0);
    lv_indev_reset(aster_ui_lvgl_indev(), NULL);
    read_entries();
    filter_entries();
    warm_visible_text();
    visible = true;
    dirty = false;
    launching = false;
    memset(&drag, 0, sizeof(drag));
    root = box(aster_ui_lvgl_screen(), 0, 0, 320, 480, BG, 0);
    const aster_ui_metrics_t m = aster_ui_metrics(view_w, view_h);
    const int status_h = aster_ui_launcher_status_height(view_w, view_h);
    lv_obj_t *bar = box(root, 0, 0, 320, 40, BG, 0);
    lv_obj_set_height(bar, status_h);
    lv_obj_t *brand_name = text(bar, "aster", 36, 0, 105, 0xd4e6b2, 16, 256);
    lv_obj_t *brand_mark = icon(bar, ICON_ASTER, 15, 0, 18, 0xd4e6b2);
    lv_obj_align(brand_name, LV_ALIGN_LEFT_MID, ax(36), 0);
    lv_obj_align(brand_mark, LV_ALIGN_LEFT_MID, ax(15), 0);
    lv_obj_t *battery_group = box(bar, 269, 0, 49, 40, BG, 0);
    lv_obj_set_height(battery_group, status_h);
    battery_label = text(battery_group, "", 0, 0, 27, DIM, 16, 144);
    lv_obj_set_style_text_align(battery_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(battery_label, LV_ALIGN_LEFT_MID, 0, 0);
    battery_graphic_create(battery_group);
    bar_time = text(bar, "--:--", 205, 0, 60, DIM, 16, 256);
    lv_obj_align(bar_time, LV_ALIGN_LEFT_MID, ax(205), 0);
    const int back_width = MAX(ax(95), m.tap * 2);
    back_button = aster_ui_action_button(root, (aster_ui_rect_t){0, 0, back_width, status_h},
                            &m, NULL, BG, 0x252d22, FG, clicked, (void *)(intptr_t)ACT_BACK);
    lv_obj_t *back_mark = icon(back_button, ICON_LEFT, 0, 0, 16, FG);
    lv_obj_align(back_mark, LV_ALIGN_LEFT_MID, m.margin, 0);
    lv_obj_t *back_label = aster_ui_control_label(back_button, "收回", back_width - m.tap,
                                                  m.body_font, FG);
    lv_obj_align(back_label, LV_ALIGN_LEFT_MID, m.tap - m.gap, 0);
    body = NULL;
    show_page(HOME);
    tick_clock();
    aster_qpanel_restore_volume();
    brightness_pending = brightness;
    saved_volume = aster_device_audio_get_volume();
    if (quiet)
        volume_pending = 0;
    sound_entry = current() ? (int)(current() - entries) : -1;
    sound_group = group;
    sound_phase = phase;
    sound_sample_ms = aster_os_uptime_ms();
    sound_launch_started = false;
    if (sound_return) {
        sound_pending = S_CLOSE;
        sound_return = false;
    }
    aster_service_logf(3, "FLUX Rev.04: %dx%d, %d entries (%d installed)", view_w, view_h, entry_n,
                       aster_service_app_count());
}

void aster_launcher_hide(void)
{
    if (!visible)
        return;
#if defined(CONFIG_ASTER_TOUCH_CALIBRATION)
    aster_touch_cal_ui_close();
#endif
    lv_indev_wait_release(aster_ui_lvgl_indev());
    aster_ui_lvgl_pointer(launcher_touch_x, launcher_touch_y, false);
    aster_touch_ui_reset(&launcher_touch_ui);
    aster_qpanel_force_close();
    save_now();
    aster_gesture_reset();
    aster_device_audio_ui_release();
    lv_obj_clean(aster_ui_lvgl_screen());
    for (int i = 0; i < RIBBONS; i++) {
        release_ribbon(i);
        ribbons[i].obj = NULL;
    }
    ribbon_cache_clear();
    sound_return = true;
    root = body = stage = back_button = bar_time = battery_label = power_label = battery_body = battery_terminal =
        battery_fill = modal = toast = NULL;
    visible = false;
    hold_ms = 0;
    clock_sec = UINT64_MAX;
}

void aster_launcher_request_show(void)
{
    want_show = true;
}

void aster_launcher_app_finished(int result)
{
    pending_notice = result == ASTER_OK || result == ASTER_ECANCELLED ? NULL
                     : launch_error(result > 0 ? ASTER_ECORRUPT : result);
    aster_launcher_request_show();
}

void aster_launcher_on_registry_change(void)
{
    dirty = true;
}

int aster_launcher_view(const char *name)
{
    for (unsigned i = 0; name && i < ARRAY_SIZE(view_names); ++i)
        if (!strcmp(name, view_names[i]))
            return (int)i;
    return -1;
}

void aster_launcher_show_page(int p)
{
    if (p >= 0 && (unsigned)p < ARRAY_SIZE(view_names))
        atomic_store(&want_page, p);
}

void aster_launcher_step_page(int dir)
{
    if (visible && page == HOME && count)
        settle((selected[group] + (dir > 0 ? 1 : -1)) * 1000);
}

uint32_t aster_launcher_idle_wait_ms(void)
{
    if (power_idle.screen_off)
        return 25;
    return visible && (drag.down || animating || launching) ? 1 : 10;
}

void aster_launcher_pump_idle(void)
{
    static bool boot_image_started;
    if (!aster_device_display_count())
        return;
    if (!boot_image_started) {
        boot_image_started = true;
        if (!visible)
            aster_splash_boot();
    }
#if defined(CONFIG_ASTER_FIRST_BOOT)
    if (aster_setup_ui_tick()) {
        aster_splash_tick();
        return;
    }
#endif
    if (!power_idle.screen_off && aster_ui_fonts_poll() && aster_ui_lvgl_screen()) {
        ribbon_cache_clear();
        /* A retired texture from the old face must never re-enter the cache.
         * Defer visible cards until the gesture settles. */
        if (stage && page == HOME) {
            for (int i = 0; i < RIBBONS; i++)
                ribbons[i].dirty_art = true;
            font_refresh_pending = true;
            warm_reset();
        }
        lv_obj_invalidate(aster_ui_lvgl_screen());
    }
    if (!visible && want_show) {
        uint64_t now = aster_os_uptime_ms();
        if (!hold_ms)
            hold_ms = now ? now : 1;
        /* Stay on the splash until the SD face can accept a warm, the installed
   * names and descriptions have been queued, and those bitmaps have landed.
   * Marking the catalog warm before the face is READY used to skip the
   * animation entirely. */
        if (!aster_font_sd_streaming() && aster_font_sd_get(ASTER_FONT_UI_PX) && !catalog_warmed) {
            read_entries();
            catalog_warmed = 1;
        }
        if (aster_splash_minimum_pending() ||
            ((aster_font_sd_streaming() || !aster_font_sd_get(ASTER_FONT_UI_PX) ||
              aster_font_sd_busy() || !catalog_warmed) &&
             now - hold_ms < 12000)) {
            aster_splash_boot();
            aster_splash_tick();
            return;
        }
        aster_splash_off();
        aster_launcher_show();
    }
    if (!visible)
        return;
#if defined(CONFIG_ASTER_TOUCH_CALIBRATION)
    if (aster_touch_cal_ui_requested()) {
        aster_gesture_reset();
        aster_touch_cal_ui_open(root);
    }
#endif
    if (dirty && !modal
#if defined(CONFIG_ASTER_TOUCH_CALIBRATION)
        && !aster_touch_cal_ui_active()
#endif
        ) {
        aster_launcher_hide();
        sound_return = false;
        aster_launcher_show();
    }
    if (pending_notice && visible && !power_idle.screen_off && !modal) {
        notify(pending_notice);
        pending_notice = NULL;
    }
    aster_touch_evt_t events[ASTER_PLAT_TOUCH_EVENT_QUEUE];
    int n = aster_device_input_poll(events, ARRAY_SIZE(events));
    uint32_t masks[ASTER_PLAT_TOUCH_EVENT_QUEUE];
    for (int i = 0; i < n; i++)
        masks[i] = events[i].contact_mask;
    aster_touch_ui_begin_batch(&launcher_touch_ui, masks, (uint8_t)n);
    for (int i = 0; i < n; i++) {
        if (aster_launcher_power_touch(events[i].contact_mask != 0))
            continue;
        struct aster_touch_ui_decision ui =
            aster_touch_ui_accept(&launcher_touch_ui, (uint8_t)i, events[i].action, events[i].slot,
                                  events[i].contact_mask);
        if (ui.reset_gesture) {
            aster_gesture_reset();
            memset(&drag, 0, sizeof(drag));
            pull = 0;
        }
        if (ui.release_pointer) {
            lv_indev_wait_release(aster_ui_lvgl_indev());
            aster_ui_lvgl_pointer(launcher_touch_x, launcher_touch_y, false);
        }
        if (ui.route) {
            launcher_touch_x = events[i].x;
            launcher_touch_y = events[i].y;
            touch(&events[i]);
        }
    }
    aster_key_evt_t keys[ASTER_PLAT_MAX_KEYS];
    while (aster_device_input_keys_poll(keys, ASTER_PLAT_MAX_KEYS) > 0) {
    }
    if (power_idle.screen_off) {
        aster_launcher_power_tick();
        if (power_idle.screen_off)
            return;
    }
    uint64_t now = aster_os_uptime_ms();
    if (drag.down && !drag.moved && !drag.handle && !drag.blocked && now - drag.started >= 650 &&
        drag.hit == selected[group] && current() && !current()->builtin) {
        drag.blocked = true;
        removal();
    }
    int a = action;
    action = ACT_NONE;
    if (a >= ACT_GROUP && a < ACT_GROUP + 4) {
        group = a - ACT_GROUP;
        filter_entries();
        show_page(HOME);
        save();
        sound_pending = S_TUNE;
    } else if (a == ACT_BACK) {
        if (page == SYSTEM && prior_page == MIXER) {
            prior_page = HOME;
            show_page(MIXER);
        } else
            show_page(HOME);
        sound_pending = S_CLOSE;
    } else if (a == ACT_FILTERS) {
        show_page(FILTERS);
        sound_pending = S_TAP;
    } else if (a == ACT_MIXER) {
        prior_page = HOME;
        sound_pending = page == MIXER ? S_CLOSE : S_TAP;
        show_page(page == MIXER ? HOME : MIXER);
    } else if (a == ACT_PREV || a == ACT_NEXT)
        settle((selected[group] + (a == ACT_PREV ? -1 : 1)) * 1000);
    else if (a == ACT_OPEN) {
        launching = true;
        animation_ms = now;
        from_pull = pull;
    } else if (a == ACT_SYSTEM) {
        prior_page = MIXER;
        show_page(SYSTEM);
        sound_pending = S_TAP;
#if defined(CONFIG_ASTER_TOUCH_CALIBRATION)
    } else if (a == ACT_TOUCH_CAL) {
        aster_gesture_reset();
        aster_touch_cal_ui_open(root);
#endif
    } else if (a == ACT_WIFI) {
        aster_wifi_settings_open(root, NULL);
        sound_pending = S_TAP;
    } else if (a == ACT_BT) {
        aster_bluetooth_settings_open(root, NULL);
        sound_pending = S_TAP;
    } else if (a == ACT_TIMEOUT) {
        timeout_index = (timeout_index + 1) % ARRAY_SIZE(screen_timeouts);
        power_idle.timeout_ms = screen_timeouts[timeout_index];
        save();
        char title[64];
        snprintf(title, sizeof(title), "自动熄屏   %s", screen_timeout_names[timeout_index]);
        if (timeout_button)
            aster_ui_update_label(lv_obj_get_child(timeout_button, 0), title,
                                  aster_ui_metrics(view_w, view_h).body_font);
    } else if (a == ACT_SCREEN_OFF) {
        aster_power_caps_t caps = {0};
        (void)aster_power_caps(&caps);
        aster_power_request_t r = {sizeof(r), ASTER_POWER_API_VERSION, ASTER_POWER_SCREEN_OFF,
                                   caps.screen_wake, 0};
        if (!aster_power_transition(&r, power_idle.brightness))
            power_idle.screen_off = true;
        else
            notify("当前设备无法熄屏。");
    } else if (a == ACT_RESTART || a == ACT_SHUTDOWN || a == ACT_SLEEP || a == ACT_USB_STORAGE) {
        aster_power_request_t request = {.size = sizeof(request),
                                         .version = ASTER_POWER_API_VERSION,
                                         .mode = a == ACT_RESTART       ? ASTER_POWER_RESTART
                                                 : a == ACT_SHUTDOWN    ? ASTER_POWER_SHUTDOWN
                                                 : a == ACT_USB_STORAGE ? ASTER_POWER_USB_STORAGE
                                                                        : ASTER_POWER_LIGHT_SLEEP};
        if (a == ACT_SLEEP) {
            aster_power_caps_t caps = {0};
            (void)aster_power_caps(&caps);
            request.wake_sources = caps.light_wake & (ASTER_WAKE_TOUCH | ASTER_WAKE_KEY);
        }
        int r = aster_power_schedule(&request);
        if (r)
            notify("当前无法执行，请稍后再试。");
    } else if (a == ACT_QUIET) {
        quiet = !quiet;
        if (quiet) {
            saved_volume = aster_device_audio_get_volume();
            volume_pending = 0;
        } else
            volume_pending = saved_volume;
        if (quiet)
            aster_device_audio_ui_stop();
        else
            sound_pending = S_TAP;
        show_page(MIXER);
        save();
    } else if (a == ACT_MOTION) {
        motion = !motion;
        save();
        sound_pending = S_TAP;
    } else if (a == ACT_CANCEL && modal) {
        lv_obj_delete(modal);
        modal = NULL;
    } else if ((a == ACT_ASK_CLEAR || a == ACT_ASK_PURGE) && modal) {
        removal_prompt(a == ACT_ASK_CLEAR ? ACT_CLEAR : ACT_PURGE);
    } else if ((a == ACT_UNINSTALL || a == ACT_PURGE || a == ACT_CLEAR) && modal) {
        lv_obj_delete(modal);
        modal = NULL;
        const bool keep_app = a == ACT_CLEAR;
        int err = keep_app ? aster_service_app_clear_data(remove_id, remove_generation)
                           : aster_service_app_uninstall(remove_id, a == ACT_PURGE, remove_generation);
        aster_service_logf(3, "flux: %s %s -> %d", keep_app ? "clear-data" : "uninstall", remove_id, err);
        if (keep_app) {
            pending_notice = !err ? "已清除数据，应用保留"
                             : err == ASTER_EAGAIN ? "正在清除数据"
                             : err == ASTER_ESTATE ? "应用已变更，请重试"
                             : err == ASTER_EBUSY ? "应用忙，请稍后重试"
                             : "清除未完成，请重试";
        } else if (err) {
            aster_service_app_t record;
            if (err == ASTER_ESTATE)
                pending_notice = "应用已变更，请重试";
            else if (!aster_service_app_find(remove_id, &record))
                pending_notice = "已卸载，清理未完成";
            else
                pending_notice = "卸载失败，请稍后重试";
        }
    }
    if (atomic_load(&want_page) >= 0) {
        int view = atomic_exchange(&want_page, -1);
        if (view >= VIEW_GROUP) {
            group = view - VIEW_GROUP;
            filter_entries();
        }
        /* HOME keeps the current category. Its card numbering is still valid
         * if the desktop is already visible and no switch is pending. */
        if (view != VIEW_HOME || page != HOME || !stage || dirty || modal || drag.down || launching)
            show_page(view == VIEW_FILTERS ? FILTERS : HOME);
    }
    if (animating && now - last_draw >= FLUX_FRAME_MS) {
        int ease = flux_scroll_ease(now - animation_ms, scroll_duration, coasting);
        phase = from_phase + (target_phase - from_phase) * ease / 1000;
        pull = from_pull * (1000 - ease) / 1000;
        if (coasting) {
            int index = wrap(nearest(phase), count);
            if (index != selected[group]) {
                selected[group] = index;
                caption();
            }
        }
        if (now - animation_ms >= scroll_duration) {
            animating = false;
            coasting = false;
            selected[group] = wrap(nearest(target_phase), count);
            phase = selected[group] * 1000;
            pull = 0;
            caption();
            save();
        }
        draw_pending = true;
    }
    if (!launching)
        sound_launch_started = false;
    if (launching && !sound_launch_started) {
        sound_pending = S_OPEN;
        sound_launch_started = true;
    }
    if (sound_pending >= 0 && volume_pending < 0) {
        sound_play(sound_pending, 0);
        sound_pending = -1;
    }
    if (launching && page == HOME && now - last_draw >= FLUX_FRAME_MS) {
        int t = motion ? MIN(1000, (int)(now - animation_ms) * 1000 / 350) : 1000;
        pull = from_pull + (370 - from_pull) * t / 1000;
        redraw();
        if (t == 1000) {
            launching = false;
            pull = 0;
            open_current();
        }
    }
    if (font_refresh_pending && !drag.down && !animating && !launching) {
        font_refresh_pending = false;
        draw_pending = true;
    }
    if (draw_pending)
        redraw();
    if (brightness_pending >= 0) {
        power_idle.brightness = brightness_pending * 255 / 100;
        if (!power_idle.screen_off)
            (void)aster_device_backlight_set(true, power_idle.brightness);
        brightness_pending = -1;
    }
    if (volume_pending >= 0) {
        uint32_t since = aster_os_cycle_us();
        (void)aster_device_audio_set_volume(volume_pending);
        volume_pending = -1;
        uint32_t elapsed = aster_os_cycle_us() - since;
        if (elapsed > slider_stats.max_set_us)
            slider_stats.max_set_us = elapsed;
    }
    if (volume_save) {
        uint8_t value = CLAMP(aster_device_audio_get_volume(), 0, 100);
        uint32_t since = aster_os_uptime32();
        (void)aster_service_kv_set("aster.qpanel", "volume", &value, 1);
        volume_save = false;
        uint32_t elapsed = aster_os_uptime32() - since;
        slider_stats.saves++;
        if (elapsed > slider_stats.max_save_ms)
            slider_stats.max_save_ms = elapsed;
    }
    int sound_now = current() ? (int)(current() - entries) : -1;
    if (sound_pending >= 0) {
        sound_play(sound_pending, 0);
        sound_pending = -1;
    } else if (visible && page == HOME && !launching && sound_group == group &&
               sound_now != sound_entry) {
        int64_t speed = drag.down ? drag.track.speed
                                  : flux_phase_speed(phase, sound_phase, now - sound_sample_ms);
        sound_play(S_TICK, speed);
    }
    sound_entry = sound_now;
    sound_group = group;
    sound_phase = phase;
    sound_sample_ms = now;
    if (toast && now >= toast_until) {
        lv_obj_delete(toast);
        toast = NULL;
    }
    if (save_due && now >= save_due && !drag.down && !animating && !launching)
        save_now();
    if (!power_idle.screen_off) {
        tick_clock();
        if (page == SYSTEM && now - system_memory_sample >= 1000)
            system_memory_refresh();
        aster_wifi_settings_tick();
        aster_qpanel_tick();
        if (!power_idle.screen_off) {
            aster_ui_lvgl_pump();
            warm_idle(now);
        }
    }
}

/* Same owner as Launcher and APP event dispatch. The waking gesture is fully
 * consumed, preventing a wake tap from launching an APP or moving a slider. */
bool aster_launcher_power_touch(bool contacts_down)
{
    power_contacts_down = contacts_down;
    return aster_power_idle_activity(&power_idle, aster_os_uptime_ms(), contacts_down);
}

static void dispatch_power_key(aster_power_key_action_t action)
{
    if (action == ASTER_KEY_ACTION_SHUTDOWN) {
        aster_power_request_t request = {sizeof(request), ASTER_POWER_API_VERSION,
                                         ASTER_POWER_SHUTDOWN, 0, 0};
        if (aster_power_schedule(&request) && visible)
            notify("当前无法执行，请稍后再试。");
    } else if (action == ASTER_KEY_ACTION_SCREEN) {
        aster_power_caps_t caps = {0};
        (void)aster_power_caps(&caps);
        aster_power_request_t request = {sizeof(request), ASTER_POWER_API_VERSION,
                                         ASTER_POWER_SCREEN_OFF, caps.screen_wake, 0};
        if (!aster_power_transition(&request, power_idle.brightness))
            power_idle.screen_off = true;
    } else if (action == ASTER_KEY_ACTION_HOME) {
        if (visible)
            atomic_store(&want_page, VIEW_HOME);
        else
            aster_qpanel_request_exit("应用");
    }
}

void aster_launcher_power_tick(void)
{
    if (!power_idle.initialized)
        return;

    static struct {
        uint64_t pressed_at;
        uint32_t code;
        bool down, woke, handled;
    } keys[8];

    uint64_t now = aster_os_uptime_ms();
    bool held = power_contacts_down;
    for (unsigned i = 0; i < ARRAY_SIZE(keys); i++)
        held |= keys[i].down;
    (void)aster_power_idle_tick(&power_idle, now, held);
    const aster_power_ops_t *ops = aster_power_ops();
    if (!ops || !ops->map_key)
        return;
    aster_power_key_t events[8];
    int n = aster_power_keys(events, ARRAY_SIZE(events));
    for (int i = 0; i < n; i++) {
        aster_power_key_t *e = &events[i];
        unsigned slot = ARRAY_SIZE(keys), free_slot = ARRAY_SIZE(keys);
        for (unsigned j = 0; j < ARRAY_SIZE(keys); j++) {
            if (keys[j].down && keys[j].code == e->code) {
                slot = j;
                break;
            }
            if (!keys[j].down && free_slot == ARRAY_SIZE(keys))
                free_slot = j;
        }
        if (e->pressed) {
            if (slot != ARRAY_SIZE(keys) || free_slot == ARRAY_SIZE(keys))
                continue;
            keys[free_slot].down = true;
            keys[free_slot].code = e->code;
            keys[free_slot].pressed_at = e->timestamp_ms;
            keys[free_slot].handled = false;
            keys[free_slot].woke = aster_power_idle_activity(&power_idle, e->timestamp_ms, true);
            continue;
        }
        if (slot == ARRAY_SIZE(keys))
            continue;
        keys[slot].down = false;
        bool consumed =
            aster_power_idle_activity(&power_idle, e->timestamp_ms, power_contacts_down);
        if (keys[slot].handled)
            continue;
        uint32_t duration = (uint32_t)(e->timestamp_ms - keys[slot].pressed_at);
        aster_power_key_action_t action = aster_power_map_key(e->code, false, duration);
        if (action == ASTER_KEY_ACTION_SHUTDOWN || (!keys[slot].woke && !consumed))
            dispatch_power_key(action);
    }
    now = aster_os_uptime_ms();
    for (unsigned i = 0; i < ARRAY_SIZE(keys); i++) {
        if (!keys[i].down || keys[i].handled)
            continue;
        uint32_t duration = (uint32_t)(now - keys[i].pressed_at);
        aster_power_key_action_t action = aster_power_map_key(keys[i].code, true, duration);
        if (action != ASTER_KEY_ACTION_NONE) {
            keys[i].handled = true;
            dispatch_power_key(action);
        }
    }
}

void aster_launcher_power_resume(void)
{
    power_idle.screen_off = false;
    power_idle.last_activity_ms = aster_os_uptime_ms();
    power_idle.wake_gesture = true;
    (void)aster_power_screen_on(power_idle.brightness);
}
