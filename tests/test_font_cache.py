"""Exercise the actual sparse SD cache with a mixed-size launcher working set."""

import json
import re
import struct
import unittest
from test_waveshare import ROOT, run_c


class SparseCache(unittest.TestCase):
    def test_bootstrap_fonts_have_real_typographic_punctuation(self):
        fonts = ROOT / 'resources/fonts'
        manifest = json.loads((fonts / 'faces.json').read_text())
        for face in manifest['faces']:
            raw = (fonts / face['file']).read_bytes()
            interval_count, glyph_count = struct.unpack_from('<II', raw, 36)
            intervals = struct.unpack_from('<I', raw, 56)[0]
            records = intervals + 12 * interval_count
            bitmaps = records + 16 * glyph_count
            spans = [struct.unpack_from('<III', raw, intervals + 12 * i)
                     for i in range(interval_count)]
            for cp in (0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026):
                with self.subTest(face=face['file'], codepoint=f'U+{cp:04X}'):
                    index = next((start + cp - lo for lo, hi, start in spans if lo <= cp <= hi), -1)
                    self.assertGreaterEqual(index, 0)
                    width, height, advance, _, _, length, offset = struct.unpack_from(
                        '<BBHhhH2xI', raw, records + 16 * index
                    )
                    self.assertGreater(advance, 0)
                    self.assertEqual(length, (width * height + 1) // 2)
                    self.assertTrue(any(raw[bitmaps + offset : bitmaps + offset + length]))

    def test_missing_curly_quotes_use_existing_punctuation(self):
        s = (ROOT / "systems/zephyr/ui/font_sd.c").read_text(encoding="utf-8")
        lookup = s[s.index("static int32_t iv_find("):s.index("static bool read_at(")]
        run_c(r'''
#include <assert.h>
#include <stdint.h>
typedef struct { uint32_t first, last, offset; } cp_iv_t;
typedef struct { cp_iv_t *ivs; uint32_t iv_cnt; } slot_t;
''' + lookup + r'''
int main(void)
{
    cp_iv_t intervals[] = {{39, 39, 0}, {69, 69, 1}, {0x300C, 0x300D, 2}};
    slot_t face = {.ivs = intervals, .iv_cnt = 3};
    uint32_t cp = 0x201C;
    int32_t index = glyph_lookup(&face, &cp);
    assert(index == 2 && cp == 0x300C && iv_cp(&face, index) == cp);
    cp = 0x201D;
    index = glyph_lookup(&face, &cp);
    assert(index == 3 && cp == 0x300D && iv_cp(&face, index) == cp);
    cp = 0x2019;
    assert(glyph_lookup(&face, &cp) == 0 && cp == 39);
    cp = 'E';
    assert(glyph_lookup(&face, &cp) == 1 && cp == 'E');
    cp = 0x2014;
    assert(glyph_lookup(&face, &cp) == -1 && cp == 0x2014);

    cp_iv_t custom[] = {{0x201C, 0x201D, 0}, {0x300C, 0x300D, 2}};
    face = (slot_t){.ivs = custom, .iv_cnt = 2};
    cp = 0x201C;
    assert(glyph_lookup(&face, &cp) == 0 && cp == 0x201C);
    face.iv_cnt = 1;
    cp = 0x2019;
    assert(glyph_lookup(&face, &cp) == -1 && cp == 0x2019);
    return 0;
}
''')

    def test_unchanged_app_caption_does_not_request_another_warm(self):
        source = (ROOT / 'systems/zephyr/ui/ui_controls.h').read_text(encoding='utf8')
        helper = source[source.index('static inline void aster_ui_update_label'):
                        source.index('static inline lv_obj_t *aster_ui_action_button')]
        run_c(r"""
#include <assert.h>
#include <string.h>
typedef struct {const char *text;} lv_obj_t;
static int warm_calls, warmed_px;
static const char *lv_label_get_text(lv_obj_t *o) {return o->text;}
static void aster_ui_font_warm(int px,const char *s) {assert(s);warm_calls++;warmed_px=px;}
static void lv_label_set_text(lv_obj_t *o,const char *s) {o->text=s;}
""" + helper + r"""
int main(void) {
    lv_obj_t label={.text=""};
    aster_ui_update_label(&label,"Package",32);
    assert(warm_calls==1 && warmed_px==32);
    for(int i=0;i<10;i++) aster_ui_update_label(&label,"Package",32);
    assert(warm_calls==1);
    aster_ui_update_label(&label,"包元数据",32);
    assert(warm_calls==2 && warmed_px==32);
    aster_ui_update_label(&label,"新的介绍",16);
    assert(warm_calls==3 && warmed_px==16);
    return 0;
}
""")

    @staticmethod
    def _cache_source():
        s = (ROOT / 'systems/zephyr/ui/font_sd.c').read_text()
        constants = '\n'.join(
            re.findall(r'^#define (?:SPARSE_(?:BYTES|N)|SCRATCH_BYTES)\s+.+$', s, re.M)
        )
        start = re.search(r'typedef struct\s*\{\s*uint8_t w,\s*h;', s).start()
        structs = s[start : s.index('static const uint8_t LUT2', start)]
        code = s[s.index('/* A synchronous UI operation') : s.index('static bool sd_get_dsc')]
        lifetime = s[
            s.index('static void cache_drop_active') : s.index('bool aster_font_sd_cache_status')
        ]
        return (
            r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdio.h>
#define ASTER_FONT_MAX_SCRATCH 2352
#define CLAMP(v,l,h) ((v)<(l)?(l):(v)>(h)?(h):(v))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define aster_service_logf(...) ((void)0)
#define ASTER_OS_READ 1
#define CPF_REC 16
typedef struct {int unused;} lv_draw_buf_t;
typedef struct {int unused;} lv_font_t;
'''
            + constants + '\n'
            + structs
            + r'''
static slot_t s_slots[2];
static bool s_inited=true;
enum {ST_EMPTY,ST_SPARSE,ST_DEAD};
static bool s_probe_first,s_repaint;
static unsigned s_generation,reload_polls;
static int aster_font_sd_poll(void){reload_polls++;return 0;}
static unsigned s_full_refs,disk_reads,live_allocs,fail_mask,io_opens,io_closes,fail_io;
static size_t live_bytes;
static bool wide_glyphs;
static struct {unsigned reads,read_bytes,evictions,misses,miss_filled,hits,load_us,max_load_us,open_us,record_us,bitmap_us,close_us,load_failures;} s_st;
static uint32_t aster_os_cycle_us(void){static uint32_t clock;return ++clock;}
static uint32_t aster_os_elapsed_us(uint32_t t){return t;}
static void *aster_os_alloc_external(unsigned n) {
 unsigned fail=fail_mask & 1u;fail_mask>>=1;
 if(fail) return NULL;
 size_t *block=malloc(sizeof(*block)+n);
 if(!block) return NULL;
 *block=n;live_bytes+=n;live_allocs++;return block+1;
}
static void aster_os_free_external(void *p) {
 if(!p) return;
 size_t *block=(size_t *)p-1;
 assert(live_allocs && live_bytes>=*block);
 live_bytes-=*block;live_allocs--;free(block);
}
typedef struct {int px;} aster_os_file_t;
static void aster_os_file_init(aster_os_file_t *f) {memset(f,0,sizeof(*f));}
static int aster_os_file_open(aster_os_file_t *f,const char *p,int flags) {assert(flags==1);if(fail_io==1){fail_io=0;return -1;}io_opens++;f->px=atoi(p);return 0;}
static int aster_os_file_close(aster_os_file_t *f) {(void)f;io_closes++;if(fail_io==3){fail_io=0;return -1;}return 0;}
static bool read_at(aster_os_file_t *f,unsigned off,void *buf,unsigned len) {
 disk_reads++;if(fail_io==2){fail_io=0;return false;}
 if(len==16) {unsigned index=(off-32)/CPF_REC;memcpy(buf,&index,4);}
 else {assert((len==64 || len==98) && off>=100000);memset(buf,((off-100000)/128+f->px)&255,len);}
 return true;
}
static void rd_rec(cp_rec_t *r,const uint8_t raw[16]) {
 uint32_t index;memcpy(&index,raw,4);memset(r,0,sizeof(*r));
 bool wide=wide_glyphs && index>=64;
 r->w=wide?14:8;r->h=wide?14:16;r->doff=index*128;r->dlen=r->w*r->h/2;
 r->adv=16*r->w+3;r->left=-2;r->top=11;
}
'''
            + code
            + lifetime
        )

    def test_per_size_cache_lru_and_lifetime(self):
        run_c(self._cache_source() + r'''
int main(void) {
 for(int i=0;i<2;i++) {s_slots[i].px=i?16:20;snprintf(s_slots[i].path,64,"%u",s_slots[i].px);s_slots[i].rec_foff=32;s_slots[i].bm_foff=100000;s_slots[i].fsize=1000000;}
 assert(!s_slots[0].cache && !live_allocs);
 for(unsigned fail=0;fail<3;fail++) {fail_mask=1u<<fail;assert(!sparse_fetch(s_slots,0x4e00,0) && !live_allocs && !s_slots[0].cache);}
 for(int pass=0;pass<3;pass++) {
  unsigned before=disk_reads;
  for(int i=0;i<100;i++) {
   slot_t *f=&s_slots[i/50];int gi=i%50;
   const struct sparse_ent *e=sparse_fetch(f,0x4e00+gi,gi);
   assert(e && e->cp==0x4e00u+(unsigned)gi && e->touched);
   assert(e->w==8 && e->h==16 && e->adv==131 && e->left==-2 && e->top==11);
   assert(e->len==64 && f->cache->mem[e->off]==gi+f->px);
  }
  if(pass) assert(disk_reads==before);
 }
 assert(s_slots[0].cache->n==50 && s_slots[1].cache->n==50 && live_allocs==6);
 assert(s_st.open_us==100 && s_st.record_us==100 && s_st.bitmap_us==100 && s_st.close_us==100 && !s_st.load_failures);
 assert(s_st.hits==200 && s_st.miss_filled==100 && s_st.load_us==400 && s_st.max_load_us==4);
 for(int gi=50;gi<500;gi++) {
  assert(sparse_fetch(s_slots,0x4e00,0));
  assert(sparse_fetch(s_slots,0x4e00+gi,gi));
 }
 unsigned before=disk_reads;
 assert(sparse_fetch(s_slots,0x4e00,0));assert(disk_reads==before && s_st.evictions>0);
 struct sparse_cache *c=s_slots[0].cache;
 for(unsigned i=0;i<c->n;i++) {
  struct sparse_ent *e=&c->entries[i];assert(e->off+e->len<=c->used);
  for(unsigned j=0;j<e->len;j++) assert(c->mem[e->off+j]==((e->cp-0x4e00+20)&255));
 }
 assert(!sparse_fetch(s_slots,0x1234,-1));
 aster_font_sd_session_begin();assert(!live_allocs && s_full_refs==1);
 assert(sparse_fetch(s_slots,0x4e00,0));assert(live_allocs==3);
 aster_font_sd_session_begin();aster_font_sd_session_end();assert(live_allocs==3);
 aster_font_sd_session_end();assert(!live_allocs && !s_slots[0].cache);
 assert(sparse_fetch(s_slots+1,0x4e00,0));aster_font_sd_cache_drop();assert(!live_allocs);
 unsigned opened=io_opens;
 aster_font_sd_io_begin();aster_font_sd_io_begin();
 for(int i=0;i<10;i++) assert(sparse_fetch(s_slots,0x5000+i,i));
 assert(io_opens==opened+1 && io_closes+1==io_opens);
 aster_font_sd_io_end();assert(io_closes+1==io_opens);
 aster_font_sd_io_end();assert(io_closes==io_opens);
 opened=io_opens;aster_font_sd_io_begin();
 for(int i=0;i<10;i++) assert(sparse_fetch(s_slots,0x5000+i,i));
 aster_font_sd_io_end();assert(io_opens==opened); /* All hits: no file. */
 aster_font_sd_io_begin();
 assert(sparse_fetch(s_slots,0x6000,50));
 assert(sparse_fetch(s_slots+1,0x6001,51)); /* Switch closes previous face. */
 assert(io_opens==io_closes+1);
 fail_io=2;assert(!sparse_fetch(s_slots+1,0x6002,52));
 assert(io_opens==io_closes && s_st.load_failures==1);
 assert(sparse_fetch(s_slots+1,0x6002,52)); /* Read error can retry. */
 aster_font_sd_io_end();assert(io_opens==io_closes);
 aster_font_sd_io_begin();fail_io=1;
 assert(!sparse_fetch(s_slots,0x7000,60));assert(io_opens==io_closes);
 assert(sparse_fetch(s_slots,0x7000,60));
 aster_font_sd_cache_drop();assert(!live_allocs && io_opens==io_closes);
 aster_font_sd_io_end(); /* Drop safely cancels an active scope. */
 unsigned failures=s_st.load_failures;fail_io=3;
 assert(sparse_fetch(s_slots,0x8000,70));
 assert(s_st.load_failures==failures+1 && io_opens==io_closes);
 aster_font_sd_cache_drop();assert(!live_allocs);
 for(unsigned i=0;i<2;i++) {
  s_slots[i].ivs=aster_os_alloc_external(24);s_slots[i].state=ST_SPARSE;
  s_slots[i].iv_cnt=2;s_slots[i].gl_cnt=100;s_slots[i].fsize=1000000;
 }
 assert(sparse_fetch(s_slots,0x9000,71));s_probe_first=true;
 aster_font_sd_reload();
 assert(!live_allocs && !s_probe_first && s_repaint && s_generation==1 && reload_polls==1);
 for(unsigned i=0;i<2;i++)assert(!s_slots[i].ivs && !s_slots[i].cache && s_slots[i].state==ST_EMPTY && !s_slots[i].iv_cnt && !s_slots[i].gl_cnt);
 return 0;
}
'''
        )

    def test_desktop_caption_cache(self):
        # 26 distinct app captions, 4 system cards and shared UI characters.
        # Interleave codepoints to exercise insertion and LRU removal at both ends.
        for platform, flags, expanded in [
            ('P4', ['ASTER_SYSTEM_ESP_IDF', 'CONFIG_IDF_TARGET_ESP32P4'], 1),
            ('other IDF', ['ASTER_SYSTEM_ESP_IDF'], 0),
            ('non-IDF', [], 0),
        ]:
            with self.subTest(platform=platform):
                config = ''.join(f'#define {flag} 1\n' for flag in flags)
                run_c(config + f'#define EXPANDED {expanded}\n' + self._cache_source() + r'''
static void expect_budget(slot_t *face, unsigned count, unsigned bytes) {
    assert(cache_acquire(face));
    assert(face->cache->limit == count && face->cache->capacity == bytes);
    assert(face->cache_bytes == sizeof(struct sparse_cache) + count * sizeof(struct sparse_ent)
                                + bytes + SCRATCH_BYTES);
}
static void glyph(unsigned index) {
    unsigned cp = index < 64 ? 32 + index : 0x4e00 + (index * 137) % 1009;
    const struct sparse_ent *e = sparse_fetch(s_slots, cp, index);
    assert(e && e->cp == cp && s_slots->cache->mem[e->off] == ((index + 14) & 255));
}
int main(void) {
    slot_t *face = s_slots;
    face->px = 14;
    strcpy(face->path, "14");
    face->rec_foff = 32;
    face->bm_foff = 100000;
    face->fsize = 1000000;
    s_slots[1].px = 20;
    expect_budget(s_slots + 1, 192, 19200);
    expect_budget(face, EXPANDED ? 512 : 192, EXPANDED ? 49152 : 9408);
    wide_glyphs = true;
    for (int pass = 0; pass < 3; ++pass) {
        unsigned before = disk_reads;
        for (unsigned i = 0; i < 64; ++i) glyph(i);
        for (unsigned card = 0; card < 26 + 4; ++card)
            for (unsigned i = 0; i < 14; ++i) glyph(64 + card * 14 + i);
        if (pass) assert((before == disk_reads) == EXPANDED);
    }
    assert((s_st.evictions == 0) == EXPANDED);
    if (EXPANDED) assert(face->cache_glyphs == 484 && face->cache_used == 45256);
    for (unsigned i = 484; i < 1000; ++i) {
        glyph(23);
        glyph(i);
    }
    unsigned before = disk_reads;
    glyph(23);
    assert(s_st.evictions && disk_reads == before);
    aster_font_sd_session_begin();
    assert(live_allocs == EXPANDED && !face->cache_bytes);
    expect_budget(face, 192, 9408);
    aster_font_sd_session_end();
    assert(live_allocs == EXPANDED && !face->cache_bytes);
    before = disk_reads;
    glyph(23);
    assert(disk_reads == before + (EXPANDED ? 0 : 2));
    aster_font_sd_cache_drop();
    assert(!live_allocs && !live_bytes);
    if (!EXPANDED) return 0;

    /* Each allocation failure must free partial state before falling back. */
    for (unsigned primary = 0; primary < 3; ++primary) {
        fail_mask = 1u << primary;
        expect_budget(face, 192, 9408);
        assert(live_allocs == 3);
        aster_font_sd_cache_drop();
        for (unsigned fallback = 0; fallback < 3; ++fallback) {
            fail_mask = (1u << primary) | (1u << (primary + 1 + fallback));
            assert(!cache_acquire(face));
            assert(!face->cache && !face->cache_bytes && !live_allocs);
        }
    }
    expect_budget(face, 512, 49152);
    aster_font_sd_cache_drop();
    assert(!live_allocs && io_opens == io_closes);
    return 0;
}
''')

    def test_p4_desktop_glyph_handoff(self):
        run_c('#define ASTER_SYSTEM_ESP_IDF 1\n#define CONFIG_IDF_TARGET_ESP32P4 1\n'
              + self._cache_source() + r'''
static void prepare(slot_t *face, unsigned px) {
    face->px = px;
    snprintf(face->path, sizeof(face->path), "%u", px);
    face->rec_foff = 32;
    face->bm_foff = 100000;
    face->fsize = 1000000;
    face->state = ST_SPARSE;
}
static void fetch(slot_t *s, unsigned i) {
    unsigned cp = 0x4e00 + (i * 137) % 1009;
    const struct sparse_ent *e = sparse_fetch(s, cp, i);
    assert(e && e->cp == cp && e->touched == s->cache->clock);
    assert(e->adv == 16 * e->w + 3 && e->left == -2 && e->top == 11);
    assert(e->w == (i < 64 ? 8 : 14) && e->h == (i < 64 ? 16 : 14));
    assert(e->len == e->w * e->h / 2 && e->off + e->len <= s->cache_used);
    for (unsigned j = 0; j < e->len; ++j)
        assert(s->cache->mem[e->off + j] == ((i + s->px) & 255));
}
static size_t populate(slot_t *s, unsigned count) {
    for (unsigned i = 0; i < count; ++i) fetch(s, i);
    assert(s->cache_glyphs == count);
    return sizeof(struct desktop_face) + count * sizeof(struct sparse_ent) + s->cache_used;
}
static void clean(void) {
    assert(!desktop_bytes && !live_bytes && !live_allocs && !s_full_refs);
    assert(io_opens == io_closes);
    for (unsigned i = 0; i < ARRAY_SIZE(s_slots); ++i)
        assert(!s_slots[i].cache && !s_slots[i].desktop && !s_slots[i].cache_bytes);
}
int main(void) {
    slot_t *caption = s_slots, *title = s_slots + 1;
    prepare(caption, 14);
    prepare(title, 20);
    wide_glyphs = true;

    /* Snapshot only populated glyphs. The guest must load even a matching
       codepoint from SD, and nested sessions keep the same guest cache. */
    size_t a = populate(caption, 400), b = populate(title, 120);
    unsigned clock = caption->cache->clock;
    aster_font_sd_session_begin();
    assert(!caption->cache && !title->cache && live_allocs == 2);
    assert(desktop_bytes == a + b && live_bytes == desktop_bytes && live_bytes <= 65536);
    unsigned before = disk_reads;
    fetch(caption, 1);
    fetch(caption, 900);
    assert(disk_reads == before + 4 && caption->cache_glyphs == 2);
    caption->cache->mem[0] ^= 1;  /* never visible after the guest exits */
    aster_font_sd_session_begin();
    aster_font_sd_session_end();
    fetch(caption, 900);
    assert(s_full_refs == 1 && disk_reads == before + 4 && desktop_bytes == a + b);
    aster_font_sd_session_end();
    assert(live_bytes == a + b && !caption->cache);
    before = disk_reads;
    assert(cache_acquire(caption) && caption->cache->clock == clock);
    assert(!caption->desktop && desktop_bytes == b && title->desktop);
    assert(populate(caption, 400) == a && disk_reads == before);
    /* A face not yet restored must survive a second launch exactly once. */
    aster_font_sd_session_begin();
    assert(live_allocs == 2 && live_bytes == a + b);
    aster_font_sd_session_end();
    assert(populate(title, 120) == b && populate(caption, 400) == a);
    assert(!desktop_bytes && disk_reads == before);
    fetch(caption, 900);
    assert(disk_reads == before + 2);  /* app-only glyph was not retained */
    aster_font_sd_cache_drop();
    clean();

    /* A second whole face would exceed the combined 64 KiB limit. */
    a = populate(caption, 512);
    b = populate(title, 128);
    assert(a < 65536 && a + b > 65536);
    aster_font_sd_session_begin();
    assert(caption->desktop && !title->desktop && desktop_bytes == a && live_bytes == a);
    aster_font_sd_session_end();
    before = disk_reads;
    fetch(caption, 511);
    assert(disk_reads == before);
    fetch(title, 1);
    assert(disk_reads == before + 2);
    aster_font_sd_cache_drop();
    clean();

    /* A small snapshot fits the fallback cache. An oversized one must be
       discarded before loading new glyphs, never partially restored. */
    for (unsigned count = 32; count <= 256; count *= 4) {
        populate(caption, count);
        aster_font_sd_session_begin();
        aster_font_sd_session_end();
        fail_mask = 1;
        before = disk_reads;
        fetch(caption, 0);
        assert(!desktop_bytes && !caption->desktop && caption->cache->capacity == 9408);
        assert(disk_reads == before + (count == 32 ? 0 : 2));
        aster_font_sd_cache_drop();
        clean();
    }

    /* Failed retention on one face must not poison other faces. */
    fetch(caption, 1);
    b = populate(title, 16);
    fail_mask = 1;
    aster_font_sd_session_begin();
    assert(!caption->desktop && title->desktop && desktop_bytes == b && live_bytes == b);
    aster_font_sd_session_end();
    aster_font_sd_cache_drop();
    clean();

    /* A foreground allocation can discard every snapshot and retry once.
       Fail the descriptor, bitmap or scratch allocation in turn. */
    for (unsigned fail = 0; fail < 3; ++fail) {
        fetch(caption, 1);
        fetch(title, 2);
        aster_font_sd_session_begin();
        assert(live_allocs == 2);
        fail_mask = 1u << fail;
        fetch(title, 2);
        assert(!desktop_bytes && !caption->desktop && !title->desktop);
        assert(live_allocs == 3 && live_bytes == title->cache_bytes);
        aster_font_sd_session_end();
        clean();
    }
    fetch(caption, 0);
    aster_font_sd_session_begin();
    fail_mask = 3;
    assert(!cache_acquire(title) && !fail_mask && !desktop_bytes && !live_allocs);
    aster_font_sd_session_end();
    clean();

    /* Invalidate both an active guest and dormant desktop on SD reload. */
    fetch(caption, 1);
    fetch(title, 2);
    aster_font_sd_session_begin();
    fetch(title, 3);
    aster_font_sd_reload();
    assert(s_generation == 1 && reload_polls == 1);
    aster_font_sd_session_end();
    clean();
    return 0;
}
''')

    def test_accelerated_font_bake_matches_scalar_edge_sampling(self):
        import importlib.util, random

        for dependency in ('numpy', 'freetype', 'fontTools'):
            if importlib.util.find_spec(dependency) is None:
                self.skipTest('optional font bake dependency unavailable: ' + dependency)
        spec = importlib.util.spec_from_file_location('cpfont_bake', ROOT / 'tools/build_cpfont.py')
        bake = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(bake)
        if bake.np is None:
            self.skipTest('optional numpy accelerator unavailable')
        numpy = bake.np
        r = random.Random(42)
        for _ in range(80):
            w, h = r.randrange(1, 45), r.randrange(1, 45)
            args = (
                bytes(r.randrange(256) for _ in range(w * h)),
                w,
                h,
                r.randrange(-8, 9),
                r.randrange(-8, 50),
                r.randrange(-4, 5),
                r.randrange(0, 15),
                r.choice([1, 2, 4]),
            )
            fast = bake.resample_anchored(*args)
            try:
                bake.np = None
                slow = bake.resample_anchored(*args)
            finally:
                bake.np = numpy
            self.assertEqual(fast, slow)

    def test_large_complete_font_passes_streaming_file_size_gate(self):
        s = (ROOT / 'systems/zephyr/services/aster_file_svc.c').read_text()
        define = re.search(r'^#define FSVC_MAX_FILE.*$', s, re.M)[0]
        a = s.index('static void receive_file(')
        b = s.index('\n\tchar tmp[192];', a)
        gate = (
            s[a:b].replace('{\n', '{\n (void)dev;(void)path;(void)want_crc;(void)off;\n', 1)
            + '\n}\n'
        )
        run_c(
            r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <errno.h>
struct device {int unused;};
static int verdict;
static void cdc_reply(const char *s,...) {va_list a;va_start(a,s);verdict=va_arg(a,int);va_end(a);}
static int aster_storage_mounted(void) {return 0;}
'''
            + define
            + '\n'
            + gate
            + r'''
int main(void) {
 receive_file(NULL,"font",19586836,0,0);assert(verdict==-ENODEV);
 receive_file(NULL,"font",27776000,0,0);assert(verdict==-ENODEV);
 receive_file(NULL,"font",FSVC_MAX_FILE+1,0,0);assert(verdict==-EFBIG);
 return 0;
}
'''
        )

    def test_native_hinting_keeps_metrics_and_grayscale_at_requested_size(self):
        import importlib.util

        for dependency in ('freetype', 'fontTools'):
            if importlib.util.find_spec(dependency) is None:
                self.skipTest('optional font bake dependency unavailable: ' + dependency)
        spec = importlib.util.spec_from_file_location('bake_hint', ROOT / 'tools/build_cpfont.py')
        bake = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(bake)
        text = set(map(ord, '音乐设置清晰中文笔画ABCxyz012345'))
        for px in (12, 14, 16, 18, 20):
            with self.subTest(px=px):
                base = bake.rasterize(
                    ROOT / 'resources/fonts/ui.ttf', px, text, bake.make_lut(1), 4
                )
                hinted = bake.rasterize(
                    ROOT / 'resources/fonts/ui.ttf',
                    px,
                    text,
                    bake.make_lut(1),
                    4,
                    bake.NATIVE_HINT_MAX_DEFAULT,
                )
                self.assertEqual(base[1], hinted[1])
                self.assertEqual(base[4:7], hinted[4:7])
                self.assertEqual([g[2] for g in base[2]], [g[2] for g in hinted[2]])
                self.assertNotEqual(base[3], hinted[3])
                levels = {
                    v for packed in hinted[3] for byte in packed for v in (byte >> 4, byte & 15)
                }
                self.assertGreater(len(levels), 8)  # Grayscale, not monochrome thresholding.
        unchanged = bake.rasterize(
            ROOT / 'resources/fonts/ui.ttf', 16, text, bake.make_lut(1), 4, 12
        )
        self.assertEqual(
            unchanged,
            bake.rasterize(ROOT / 'resources/fonts/ui.ttf', 16, text, bake.make_lut(1), 4),
        )
        for px in (24, 32, 40):
            with self.subTest(large_px=px):
                args = (ROOT / 'resources/fonts/ui.ttf', px, text, bake.make_lut(1), 4)
                self.assertEqual(bake.rasterize(*args),
                                 bake.rasterize(*args, bake.NATIVE_HINT_MAX_DEFAULT))
