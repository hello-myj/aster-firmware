/* SPDX-License-Identifier: MIT */
#include "aster_screenshot.h"
#include "aster_mem.h"
#include "../../modules/imgdec/vendor/miniz.h"
#include <stdio.h>
#include <string.h>

enum { SHOT_CHUNK = 480, SHOT_WIDTH_MAX = 1024, SHOT_ZLIB_CAP = 128 * 1024 };

/* Flatten a span of the image in wire (little-endian RGB565) order. All spans
 * start and end on pixel boundaries, even when they cross a padded row. */
static void copy_span(const aster_shot_frame_t *frame, size_t offset,
                      uint8_t *out, size_t count)
{
    size_t row_bytes = (size_t)frame->width * 2;
    if (frame->width == frame->stride && !frame->big_endian) {
        memcpy(out, frame->pixels + offset, count);
        return;
    }
    while (count) {
        size_t x = offset % row_bytes;
        size_t row = offset / row_bytes;
        const uint8_t *in = frame->pixels + row * frame->stride * 2 + x;
        size_t n = row_bytes - x;
        if (n > count)
            n = count;
        if (frame->big_endian) {
            for (size_t i = 0; i < n; i += 2) {
                out[i] = in[i + 1];
                out[i + 1] = in[i];
            }
        } else {
            memcpy(out, in, n);
        }
        out += n;
        offset += n;
        count -= n;
    }
}

static size_t compress_frame(const aster_shot_frame_t *frame, size_t raw_bytes, uint8_t *out)
{
    tdefl_compressor *comp = aster_psram_alloc(sizeof(*comp));
    if (!comp)
        return 0;
    size_t consumed = 0, produced = 0;
    uint8_t input[SHOT_CHUNK];
    tdefl_status status = tdefl_init(comp, NULL, NULL,
        (int)tdefl_create_comp_flags_from_zip_params(MZ_BEST_SPEED, 15, MZ_DEFAULT_STRATEGY));
    while (status == TDEFL_STATUS_OKAY && produced < SHOT_ZLIB_CAP) {
        size_t n = raw_bytes - consumed;
        if (n > sizeof(input))
            n = sizeof(input);
        copy_span(frame, consumed, input, n);
        size_t available = SHOT_ZLIB_CAP - produced;
        status = tdefl_compress(comp, input, &n, out + produced, &available,
                                raw_bytes - consumed <= sizeof(input) ?
                                TDEFL_FINISH : TDEFL_NO_FLUSH);
        consumed += n;
        produced += available;
        if (!n && !available)
            break;
    }
    aster_psram_free(comp);
    return status == TDEFL_STATUS_DONE && consumed == raw_bytes &&
           produced < raw_bytes ? produced : 0;
}

static void encode_base64(const uint8_t *src, size_t n, char *dst)
{
    static const char digits[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t output = 0;
    for (size_t i = 0; i < n; i += 3) {
        size_t remain = n - i;
        unsigned word = (unsigned)src[i] << 16;
        if (remain > 1)
            word |= (unsigned)src[i + 1] << 8;
        if (remain > 2)
            word |= src[i + 2];
        dst[output++] = digits[word >> 18];
        dst[output++] = digits[(word >> 12) & 63];
        dst[output++] = remain > 1 ? digits[(word >> 6) & 63] : '=';
        dst[output++] = remain > 2 ? digits[word & 63] : '=';
    }
    dst[output] = '\0';
}

bool aster_shot_send(const aster_shot_frame_t *frame, aster_shot_emit_fn emit, void *context)
{
    if (!frame->pixels || !frame->width || !frame->height ||
        frame->width > SHOT_WIDTH_MAX || frame->height > SHOT_WIDTH_MAX ||
        frame->stride < frame->width ||
        frame->stride > SIZE_MAX / 2 / frame->height) {
        emit(context, "SHOT err invalid-frame");
        return false;
    }
    size_t raw_bytes = (size_t)frame->width * frame->height * 2;
    uint8_t *compressed = aster_psram_alloc(SHOT_ZLIB_CAP);
    size_t compressed_len = compressed ? compress_frame(frame, raw_bytes, compressed) : 0;
    size_t length = compressed_len ? compressed_len : raw_bytes;
    if (!compressed_len) {
        aster_psram_free(compressed);
        compressed = NULL;
    }

    char line[32 + SHOT_CHUNK * 4 / 3];
    snprintf(line, sizeof(line), "SHOT hdr %ux%u %s %u", (unsigned)frame->width,
             (unsigned)frame->height, compressed ? "zlib" : "raw", (unsigned)length);
    emit(context, line);

    mz_ulong crc = 0;
    uint8_t raw[SHOT_CHUNK];
    for (size_t pos = 0; pos < length; pos += SHOT_CHUNK) {
        size_t n = length - pos;
        if (n > SHOT_CHUNK)
            n = SHOT_CHUNK;
        const uint8_t *chunk = compressed ? compressed + pos : raw;
        if (!compressed)
            copy_span(frame, pos, raw, n);
        crc = mz_crc32(crc, chunk, n);
        int prefix = snprintf(line, sizeof(line), "SHOT b64 %04u ",
                              (unsigned)(pos / SHOT_CHUNK));
        encode_base64(chunk, n, line + prefix);
        emit(context, line);
    }
    snprintf(line, sizeof(line), "SHOT end %08x", (unsigned)crc);
    emit(context, line);
    aster_psram_free(compressed);
    return true;
}
