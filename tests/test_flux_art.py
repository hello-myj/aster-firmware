"""Round-trip generated RGB565 cards with exactly the measured span storage."""
import unittest

from test_waveshare import ROOT, run_c


class FluxArt(unittest.TestCase):
    def test_exact_size_and_lossless_spans(self):
        header = ROOT / 'systems/zephyr/ui/launcher/flux_art.h'
        run_c(f'#include "{header.as_posix()}"\n' + r'''
#include <assert.h>
#include <stdlib.h>

static uint16_t src[FLUX_ART_PIXELS], dst[FLUX_ART_PIXELS];

static size_t check(void)
{
    size_t words = flux_art_pack(src, NULL);
    uint16_t *packed = words ? malloc(words * sizeof(*packed)) : NULL;
    assert(!words || packed);
    assert(flux_art_pack(src, packed) == words);
    for (size_t i = 0; i < FLUX_ART_PIXELS; i++)
        dst[i] = (uint16_t)~src[i];
    flux_art_unpack(dst, src[0], packed, words);
    assert(!memcmp(src, dst, sizeof(src)));
    free(packed);
    return words;
}

int main(void)
{
    const size_t n = FLUX_ART_PIXELS;
    for (size_t i = 0; i < n; i++)
        src[i] = 0xf81f;
    assert(check() == 0);

    /* Two single pixels at the boundaries and one span crossing a row. */
    src[1] = src[n - 1] = 0;
    src[FLUX_ART_WIDTH - 1] = src[FLUX_ART_WIDTH] = 0xffff;
    assert(check() == 3 * 2 + 4);

    /* Only pixel zero supplies the background, leaving one maximal span. */
    for (size_t i = 1; i < n; i++)
        src[i] = 0;
    assert(check() == 2 + n - 1);

    /* Alternating pixels require 75,600 words even though each offset fits. */
    for (size_t i = 0; i < n; i++)
        src[i] = i & 1;
    size_t words = check();
    assert(words == 3 * (n / 2) && words > UINT16_MAX);

    uint32_t state = 12345;
    for (size_t i = 1; i < n; i++) {
        state = state * 1664525u + 1013904223u;
        src[i] = state >> 31 ? (uint16_t)state : src[0];
    }
    check();
    return 0;
}
''')
