/* SPDX-License-Identifier: MIT */
/* Exercise the IDF scaler and guest surface lifecycle with a retained LCD. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static unsigned allocations;
static void *dirty_malloc(size_t bytes)
{
    allocations++;
    void *p = malloc(bytes);
    assert(p);
    return memset(p, 0xad, bytes);
}

#define malloc dirty_malloc
#include "graphics.c"
#undef malloc
#include "display_write.inc"

enum { PANEL = 480, ALLOC = 1027 };
static _Alignas(64) uint8_t memory[1024 * 1024];
static uint16_t glass[PANEL][PANEL], expected[PANEL * PANEL];
static uint32_t handle, pixels, width, height, dw, dh, transfer_height;
static unsigned submissions;
static bool frozen, fail;

bool aster_idf_app_glass_frozen(void) { return frozen; }
wasm_module_inst_t wasm_runtime_get_module_inst(wasm_exec_env_t env)
{
    return (wasm_module_inst_t)env;
}
bool wasm_runtime_get_app_addr_range(wasm_module_inst_t inst, uint64_t off, uint64_t *a, uint64_t *b)
{
    (void)inst;
    if (a)
        *a = 0;
    *b = sizeof(memory);
    return off < *b;
}
void *wasm_runtime_addr_app_to_native(wasm_module_inst_t inst, uint64_t off)
{
    (void)inst;
    assert(off < sizeof(memory));
    return memory + off;
}
uint64_t wasm_runtime_module_malloc(wasm_module_inst_t inst, uint64_t bytes, void **out)
{
    assert(bytes <= sizeof(memory) - ALLOC);
    *out = wasm_runtime_addr_app_to_native(inst, ALLOC);
    return ALLOC;
}
void wasm_runtime_module_free(wasm_module_inst_t inst, uint64_t off)
{
    (void)inst;
    assert(off == ALLOC);
}

static int lcd(const uint8_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pitch)
{
    assert(!frozen && !x && w == PANEL && pitch == PANEL);
    assert(h == transfer_height && y == (PANEL - h) / 2);
    submissions++;
    if (fail)
        return -1;
    for (uint32_t row = 0; row < h; row++)
        memcpy(glass[y + row], p + row * pitch * 2, w * 2);
    return 0;
}

static uint32_t readback(void)
{
    uint32_t buffer[8];
    assert(!acquire(NULL, handle, 256, sizeof(buffer)));
    memcpy(buffer, memory + 256, sizeof(buffer));
    assert(buffer[3] == width && buffer[4] == height && buffer[5] == 2 * width);
    assert(buffer[7] == ASTER_SURFACE_F_SCALE_FIT && !(buffer[2] % 64));
    return buffer[2];
}

static void check_pixels(void)
{
    assert(readback() == pixels && !memcmp(memory + pixels, expected, width * height * 2));
    uint32_t left = (PANEL - dw) / 2, top = (PANEL - dh) / 2;
    for (uint32_t y = 0; y < PANEL; y++)
        for (uint32_t x = 0; x < PANEL; x++) {
            uint16_t color = 0;
            if (x >= left && x < left + dw && y >= top && y < top + dh)
                color = expected[((y - top) * height / dh) * width + (x - left) * width / dw];
            assert(glass[y][x] == color);
        }
}

static void full(uint32_t offset, unsigned seed)
{
    uint32_t bytes = width * height * 2;
    for (uint32_t i = 0; i < width * height; i++)
        expected[i] = (uint16_t)((i * 313u) ^ seed);
    memcpy(memory + offset, expected, bytes);
    uint8_t before = memory[pixels - 1], after = memory[pixels + bytes];
    unsigned count = submissions, allocs = allocations;
    assert(!flush(NULL, handle, offset, 0, 0, width, height, width));
    assert(allocations == allocs && submissions == count + 1);
    assert(memory[pixels - 1] == before && memory[pixels + bytes] == after);
    check_pixels();
}

static void run(uint32_t w, uint32_t h, uint32_t scaled_w, uint32_t scaled_h, bool packed)
{
    width = w;
    height = h;
    dw = scaled_w;
    dh = scaled_h;
    memset(glass, 0x73, sizeof(glass));
    aster_surface_desc_t desc = {sizeof(desc), 1, w, h, ASTER_PIXEL_RGB565, ASTER_SURFACE_F_SCALE_FIT};
    memcpy(memory + 64, &desc, sizeof(desc));
    assert(!create(NULL, 64, sizeof(desc), 128));
    memcpy(&handle, memory + 128, sizeof(handle));
    pixels = readback();
    uint32_t last = sizeof(memory) - w * h * 2;
    transfer_height = PANEL;
    unsigned count = submissions;
    frozen = true;
    assert(!present(NULL, handle) && submissions == count && glass[0][0] == 0x7373);
    frozen = false;
    full(last, 0x12ab);     /* exactly the last valid guest span */
    transfer_height = CONFIG_ASTER_BOARD_OSPTEK_P4 && packed ? dh : PANEL;
    full(last, 0x12ab);     /* identical frames must still reach the LCD */
    full(last - 1, 0x37ec); /* odd guest address */
    full(pixels, 0xa972);   /* acquired backing itself */
    full(pixels + 1, 0x1212);
    full(pixels - 1, 0xb101);

    /* Partial pitched update after a full flush, including the bottom-right pixel. */
    const uint16_t patch[] = {1, 2, 0xdead, 3, 4};
    memcpy(memory + last, patch, sizeof(patch));
    memcpy(expected + (h - 1) * w - 2, patch, 4);
    memcpy(expected + h * w - 2, patch + 3, 4);
    assert(!flush(NULL, handle, last, w - 2, h - 2, 2, 2, 3));
    check_pixels();

    count = submissions;
    assert(flush(NULL, handle, 0, 0, 0, w, h, w) == ASTER_EINVAL);
    assert(flush(NULL, handle, last + 1, 0, 0, w, h, w) == ASTER_EINVAL);
    assert(flush(NULL, handle, last, 1, 0, w, h, w) == ASTER_EINVAL);
    assert(flush(NULL, handle, last, 0, 1, w, h, w) == ASTER_EINVAL);
    assert(flush(NULL, handle, last, 0, 0, w, h, w - 1) == ASTER_EINVAL);
    assert(flush(NULL, handle, last, 0, 0, w, h, UINT32_MAX) == ASTER_EINVAL);
    assert(submissions == count);
    check_pixels();

    fail = true;
    assert(present(NULL, handle) == ASTER_EIO && submissions == count + 1);
    fail = false;
    transfer_height = PANEL;
    memset(glass, 0x36, sizeof(glass));
    assert(!present(NULL, handle) && submissions == count + 2);
    check_pixels();
    frozen = true;
    memset(glass, 0x44, sizeof(glass));
    assert(!present(NULL, handle) && submissions == count + 2);
    assert(glass[0][0] == 0x4444);
    frozen = false;
    assert(!present(NULL, handle) && submissions == count + 3);
    check_pixels();
    /* A system overlay can open and close without any guest present while frozen. */
    static uint16_t overlay[PANEL * PANEL];
    memset(overlay, 0x55, sizeof(overlay));
    assert(!aster_plat_display_write_at((const uint8_t *)overlay, 0, 0, PANEL, PANEL, PANEL));
    assert(glass[0][0] == 0x5555);
    assert(!present(NULL, handle) && submissions == count + 5);
    check_pixels();
    aster_idf_graphics_abort_frame(); /* VM pause/resume */
    memset(glass, 0x47, sizeof(glass));
    assert(!present(NULL, handle) && submissions == count + 6);
    check_pixels();
    assert(!destroy(NULL, handle));
}

int main(void)
{
    const aster_idf_io_t backend = {.width = PANEL, .height = PANEL, .present = lcd};
    aster_idf_set_io(&backend);
    run(240, 160, 480, 320, true); /* 2x */
    run(320, 202, 480, 303, true); /* 3/2, unequal top/bottom bars */
    run(360, 240, 480, 320, true); /* 4/3 */
    run(241, 157, 480, 312, false); /* generic scaler */
    run(161, 240, 322, 480, false); /* side bars */
    run(240, 240, 480, 480, true); /* no bars */
    run(480, 480, 480, 480, false); /* unscaled guest surface */
    return 0;
}
