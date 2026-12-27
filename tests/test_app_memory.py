# SPDX-License-Identifier: MIT
"""Check the IDF heap plan against package limits and contiguous PSRAM."""
import unittest

from test_waveshare import ROOT, run_c


class AppMemory(unittest.TestCase):
    def test_idf_memory_plan(self):
        header = ROOT / 'common/package/aster_app_memory.h'
        run_c('#include "' + header.as_posix() + '"\n' + r'''
#include <assert.h>
#define PAGE ASTER_WASM_PAGE_SIZE
#define MIB (1024u * 1024u)

int main(void)
{
    aster_idf_memory_plan_t p;
    assert(!aster_idf_memory_plan(&p, PAGE-1, 0, 0, 0, 0, 0, false));
    assert(!aster_idf_memory_plan(&p, MIB, PAGE, 2*PAGE, 0, 3*PAGE, 3*PAGE, false));
    assert(p.initial == 3*PAGE && p.available == 2*PAGE);

    /* Same folded AOT, different manifest initial. A 480-square canvas
     * needs 460800 bytes plus alignment before allocator overhead. */
    assert(aster_idf_memory_plan(&p, 27*MIB, 12*PAGE, MIB, 8*PAGE, 30576, 30576, false));
    assert(p.heap == 4*PAGE && p.max_pages == 0);
    assert(aster_idf_memory_plan(&p, 27*MIB, PAGE, MIB, 8*PAGE, 30576, 30576, false));
    assert(p.heap == 15*PAGE && p.max_pages == 0);

    /* The board's contiguous free block can bind before the package maximum. */
    assert(aster_idf_memory_plan(&p, 9*PAGE-1, 6*PAGE, 4*MIB, 2*MIB, 6*PAGE, 4*MIB, true));
    assert(p.available == 8*PAGE && p.heap == PAGE && p.max_pages == 6);
    assert(aster_idf_memory_plan(&p, MIB, 7*PAGE, 8*PAGE, MIB, 7*PAGE, 8*PAGE, false));
    assert(!p.heap && p.max_pages == 8);
    assert(aster_idf_memory_plan(&p, MIB, 8*PAGE, 8*PAGE, MIB, 0, 0, false));
    assert(!p.heap && p.max_pages == 8);

    /* On-demand memory without a declared maximum keeps the module limit.
     * Shared AOT must instead fit the current contiguous block at startup. */
    assert(aster_idf_memory_plan(&p, 8*MIB, PAGE, 0, 0, 2*PAGE, 6*MIB, false));
    assert(p.initial == 2*PAGE && p.heap == MIB && p.max_pages == 0);
    assert(aster_idf_memory_plan(&p, 8*MIB, PAGE, 0, 6*MIB, PAGE, 8*MIB, true));
    assert(p.heap == 2*MIB && p.max_pages == 95);
    assert(aster_idf_memory_plan(&p, 8*MIB, PAGE, 4*MIB, MIB+1, PAGE, 4*MIB, false));
    assert(p.heap == MIB+1 && p.max_pages == 46);
    return 0;
}
''')
