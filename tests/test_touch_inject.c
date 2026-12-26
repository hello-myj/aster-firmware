/* SPDX-License-Identifier: MIT */
#include "graphics.h"
#include "services.h"
#include <assert.h>

static _Alignas(64) unsigned char memory[128 * 1024];
static int64_t ms = 0xffffffffLL;
static int physical = -1;
static bool frozen, stopping;
static unsigned ui_calls, calls;
static aster_event_t last;

int64_t esp_timer_get_time(void) { return ms * 1000; }
bool aster_idf_app_glass_frozen(void) { return frozen; }
bool aster_idf_stop_is_requested(void) { return stopping; }
wasm_module_inst_t wasm_runtime_get_module_inst(wasm_exec_env_t env)
{
    return (wasm_module_inst_t)env;
}
bool wasm_runtime_get_app_addr_range(wasm_module_inst_t i, uint64_t off, uint64_t *a, uint64_t *b)
{
    (void)i;
    if (a)
        *a = 0;
    *b = sizeof(memory);
    return off < *b;
}
void *wasm_runtime_addr_app_to_native(wasm_module_inst_t i, uint64_t off)
{
    (void)i;
    assert(off < sizeof(memory));
    return memory + off;
}
uint64_t wasm_runtime_module_malloc(wasm_module_inst_t i, uint64_t bytes, void **out)
{
    assert(bytes <= sizeof(memory) - 1024);
    *out = wasm_runtime_addr_app_to_native(i, 1024);
    return 1024;
}
void wasm_runtime_module_free(wasm_module_inst_t i, uint64_t off)
{
    (void)i;
    assert(off == 1024);
}

static int panel(const uint8_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pitch)
{
    (void)p; (void)x; (void)y; (void)w; (void)h; (void)pitch;
    assert(0);
    return -1;
}
static int read_frame(aster_idf_touch_point_t *points)
{
    points[0] = (aster_idf_touch_point_t){120, 240};
    return physical;
}
static bool system_touch(void *p)
{
    const aster_event_t *event = p;
    assert(event->u.touch.slot == 0 && event->u.touch.x == 120 && event->u.touch.y == 240);
    ui_calls++;
    return frozen;
}
static int snapshot(unsigned max, aster_touch_point_t *out)
{
    int n = aster_idf_svc_graphics(NULL, ASTER_OP_aster_input_touch, 256, max, 0, 0, 0);
    assert(n >= 0 && (unsigned)n <= max);
    memcpy(out, memory + 256, n * sizeof(*out));
    return n;
}
enum hook { HOOK_EVENT };
typedef struct { wasm_module_inst_t instance; } guest_hooks_t;

static bool call(const guest_hooks_t *guest, enum hook hook, uint32_t *a)
{
    static uint32_t mask;
    assert(hook == HOOK_EVENT);
    memcpy(&last, wasm_runtime_addr_app_to_native(guest->instance, a[0]), sizeof(last));
    assert(last.type == ASTER_EVENT_TOUCH && last.timestamp_ms == (uint64_t)ms && !last.flags);
    assert(last.size == sizeof(last) && last.version == 1);
    assert(last.u.touch.slot < ASTER_IDF_MAX_TOUCH);
    uint32_t bit = 1u << last.u.touch.slot;
    if (last.u.touch.action == ASTER_TOUCH_DOWN) {
        assert(!(mask & bit));
        mask |= bit;
    } else {
        assert(mask & bit);
        if (last.u.touch.action == ASTER_TOUCH_UP)
            mask &= ~bit;
    }
    aster_touch_point_t points[5];
    int n = snapshot(5, points);
    assert(n == __builtin_popcount(mask));
    if (last.u.touch.action != ASTER_TOUCH_UP) {
        int j = 0;
        while (j < n && (points[j].x != last.u.touch.x || points[j].y != last.u.touch.y ||
                         points[j].action != last.u.touch.action))
            j++;
        assert(j < n);
    }
    calls++;
    return true;
}
static void pump(int elapsed)
{
    ms += elapsed;
    aster_idf_ui_hooks_t ui_hooks = {.touch = system_touch};
    wasm_module_inst_t instance = NULL;
    guest_hooks_t guest = {.instance = instance};
    uint32_t args[1], event_offset = 64;
    aster_event_t *event = wasm_runtime_addr_app_to_native(instance, event_offset);
    int exited = 0;
#include "touch_loop.inc"
    return;
cleanup:
    assert(0);
}

#define CMD(...) aster_idf_touch_command(sizeof((char *[]){__VA_ARGS__}) / sizeof(char *), \
                                         (char *[]){__VA_ARGS__})

int main(void)
{
    aster_idf_io_t io = {.width = 480, .height = 480, .max_touch_points = 5,
                         .touch_frame = read_frame, .present = panel};
    aster_idf_set_io(&io);
    assert(CMD("tap", "1", "2") == ASTER_ESTATE);
    aster_surface_desc_t desc = {.size = sizeof(desc), .version = 1, .width = 320, .height = 160,
                                 .flags = ASTER_SURFACE_F_SCALE_FIT, .format = ASTER_PIXEL_RGB565};
    memcpy(memory + 512, &desc, sizeof(desc));
    assert(!aster_idf_svc_graphics(NULL, ASTER_OP_aster_surface_create, 512, sizeof(desc), 600, 0, 0));
    pump(0);
    assert(CMD("down", "5", "1", "2") == ASTER_EINVAL);
    assert(CMD("down", "0", "480", "2") == ASTER_EINVAL);
    assert(CMD("down", "-1", "1", "2") == ASTER_EINVAL);
    assert(CMD("up", "") == ASTER_EINVAL);
    assert(CMD("up", "1", "2") == ASTER_EINVAL);
    assert(CMD("move", "0", "1", "1") == ASTER_ESTATE);
    assert(CMD("swipe", "0", "0", "0", "480", "1") == ASTER_EINVAL);
    assert(CMD("tap", "2", "3", "0") == ASTER_EINVAL);
    assert(CMD("tap", "2", "3", "5001") == ASTER_EINVAL);
    assert(CMD("tap", "2", "3", "4294967297") == ASTER_EINVAL);
    assert(CMD("tap", "2", "3x") == ASTER_EINVAL);

    assert(!CMD("down", "4", "479", "479"));
    assert(CMD("down", "4", "1", "2") == ASTER_ESTATE);
    assert(!CMD("down", "1", "0", "0"));
    assert(!CMD("move", "4", "240", "240"));
    assert(CMD("tap", "2", "3") == ASTER_EBUSY);
    assert(!aster_idf_touch_event(&last)); /* launcher cannot drain the queue */
    pump(1);
    aster_touch_point_t points[5];
    assert(calls == 3 && snapshot(5, points) == 2);
    assert(!points[0].x && !points[0].y && points[0].action == ASTER_TOUCH_DOWN);
    assert(points[1].x == 160 && points[1].y == 80 && points[1].action == ASTER_TOUCH_MOVE);
    assert(!CMD("state"));
    assert(!CMD("up", "1"));
    assert(CMD("up", "1") == ASTER_ESTATE);
    pump(0);
    assert(snapshot(1, points) == 1 && points[0].x == 160);
    assert(!CMD("up", "4"));
    pump(0);
    assert(snapshot(5, points) == 0 && last.u.touch.slot == 4 && last.u.touch.x == 160);

    assert(!CMD("tap", "479", "479"));
    pump(100);
    assert(last.u.touch.x == 319 && last.u.touch.y == 159);
    pump(59);
    assert(snapshot(5, points) == 1);
    pump(1);
    assert(snapshot(5, points) == 0);
    assert(!CMD("tap", "4", "5", "5000"));
    assert(!CMD("swipe", "479", "479", "0", "0", "32"));
    pump(0);
    pump(4999);
    assert(last.u.touch.action == ASTER_TOUCH_DOWN && last.u.touch.x == 2);
    pump(1);
    assert(last.u.touch.action == ASTER_TOUCH_DOWN && last.u.touch.x == 319);
    pump(32);
    assert(last.u.touch.action == ASTER_TOUCH_UP && !last.u.touch.x && !last.u.touch.y);
    assert(!CMD("swipe", "240", "479", "240", "1", "64"));
    pump(0);
    pump(32);
    assert(last.u.touch.action == ASTER_TOUCH_MOVE && last.u.touch.y == 80);
    pump(32);
    assert(!ui_calls && !last.u.touch.y && last.u.touch.action == ASTER_TOUCH_UP);

    assert(!CMD("down", "3", "1", "2") && !CMD("down", "1", "2", "1"));
    pump(0);
    for (int n = 0; n < 32; n++)
        assert(!CMD("move", "1", "3", "4"));
    assert(CMD("up", "1") == ASTER_EBUSY);
    unsigned before = calls;
    assert(!CMD("cancel"));
    pump(0);
    assert(calls == before + 2 && !snapshot(5, points) && !ui_calls);
    assert(!CMD("down", "0", "1", "2"));
    pump(0);
    pump(15000);
    assert(!snapshot(5, points) && last.u.touch.action == ASTER_TOUCH_UP);

    /* A real finger preempts the swipe, with a synthetic UP first. */
    assert(!CMD("swipe", "240", "479", "240", "1", "5000"));
    pump(0);
    physical = 1;
    before = calls;
    pump(20);
    assert(ui_calls == 1 && calls == before + 2 && last.u.touch.x == 80 && last.u.touch.y == 80);
    assert(CMD("tap", "1", "2") == ASTER_ESTATE);
    physical = 0;
    pump(0);
    assert(ui_calls == 2 && last.u.touch.action == ASTER_TOUCH_UP);
    pump(0);
    assert(!CMD("tap", "1", "2"));
    frozen = true;
    before = calls;
    pump(200);
    assert(CMD("tap", "1", "2") == ASTER_ESTATE && before == calls);
    frozen = false;
    pump(0);
    stopping = true;
    assert(CMD("tap", "1", "2") == ASTER_ESTATE);
    stopping = false;
    assert(!CMD("tap", "1", "2"));
    aster_idf_graphics_reset_touch(); /* pause */
    assert(CMD("tap", "1", "2") == ASTER_ESTATE);
    pump(0);
    assert(before == calls && !CMD("tap", "1", "2"));
    pump(0);
    aster_idf_graphics_cleanup();
    assert(!CMD("state") && !snapshot(5, points));
    pump(100);
    assert(calls == before + 1);
    io.touch_frame = NULL;
    aster_idf_set_io(&io);
    pump(0);
    assert(CMD("tap", "1", "2") == ASTER_ENODEV);
}
