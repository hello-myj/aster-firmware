"""Run the real startup and install decisions against an in-memory font set."""
import unittest
from test_waveshare import ROOT, run_c


def section(text, start, end):
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


class SetupWithoutStore(unittest.TestCase):
    def test_factory_source_migrates_without_rewriting_custom_settings(self):
        src = (ROOT / 'systems/shared/setup/aster_setup.c').read_text()
        choose = section(src, '        if (aster_kv_get("aster.setup", "server", snapshot.server,',
                         '        stack = aster_dram_alloc')
        run_c(r'''
#include <stdbool.h>
#include <assert.h>
#include <string.h>
#define ASTER_SETUP_DEFAULT_SOURCE "https://aster-releases.obs.cn-south-1.myhuaweicloud.com/aster-source-v5.json"
static const char prior[] = "https://aster-releases.obs.cn-south-1.myhuaweicloud.com/aster-source.json";
static struct {char server[192];} snapshot;
static bool configured_source;
static const char *value;
static size_t bytes;
static int aster_kv_get(const char *owner,const char *key,char *out,size_t max,size_t *n){
    assert(!strcmp(owner,"aster.setup") && !strcmp(key,"server"));
    if(!value || bytes>max)return -1;
    memcpy(out,value,bytes);*n=bytes;return 0;
}
static bool aster_setup_server_url(const char *url){return !strncmp(url,"https://",8);}
static void load(const char *stored, size_t size) {
    value=stored;bytes=size;memset(&snapshot,0,sizeof(snapshot));size_t n=0;
''' + choose + r'''
}
int main(void) {
    load(NULL,0);assert(!configured_source && !strcmp(snapshot.server,ASTER_SETUP_DEFAULT_SOURCE));
    for(size_t n=sizeof(prior)-1;n<=sizeof(prior);++n){
        load(prior,n);assert(configured_source && !strcmp(snapshot.server,ASTER_SETUP_DEFAULT_SOURCE));
    }
    const char custom[]="https://my.example/aster-source.json";
    load(custom,sizeof(custom));assert(configured_source && !strcmp(snapshot.server,custom));
    const char other[]="https://aster-releases.obs.cn-south-1.myhuaweicloud.com/aster-source.json.custom";
    load(other,sizeof(other)-1);assert(configured_source && !strcmp(snapshot.server,other));
}
''')

    def test_boot_and_repair(self):
        src = (ROOT / 'systems/shared/setup/aster_setup.c').read_text()
        sizes = section(src, 'static const uint8_t sizes[]', '\n')
        checks = section(src, 'static bool fonts_complete(', '#if defined(CONFIG_ASTER_USB_SD_READER)')
        startup = section(src, '    bool force = forced_boot;', '    k_mutex_lock(&lock, K_FOREVER);')
        install = section(src, '    phase(ASTER_SETUP_INSTALL);', 'static void worker_impl(')
        offline = section(src, 'int rc = resources_complete() ?', '\n')
        for value in (None, 0, 1):
            with self.subTest(config=value):
                option = '' if value is None else f'#define CONFIG_ASTER_BOOT_WITHOUT_STORE {value}\n'
                run_c(option + f'#define OPTIONAL {int(value == 1)}\n' +
                      f'#include "{(ROOT / "common/include/aster_bytes.h").as_posix()}"\n' +
                      sizes + '\n' + STUBS + checks +
                      'static void startup(void) {\n' + startup +
                      '    (void)use_saved_source; ++needs_setup;\n}\n' +
                      'static int offline_commit(void) {\n' + offline + '\nreturn rc;\n}\n' +
                      'static int finish_install(void) {\n    int rc;\n' + install + CASES)


STUBS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define ASTER_FONTS_DIR "/fonts"
#define PARTS "/setup"
#define FS_O_READ 1
#define FS_SEEK_SET 0
enum { ASTER_SETUP_DONE = 1, ASTER_SETUP_INSTALL };
static unsigned last_phase, needs_setup, writes, deletes, lookups, seen, opened;
static bool forced_boot, source_boot, mounted = true, installed, allocation_fails;
static int pending_rc = -ENOENT, missing = -1, broken;
static size_t pending_length;
static struct { const char *server, *market; } endpoints = {"server", "market"}, *c = &endpoints;
static void phase(unsigned value) { last_phase = value; }

struct fs_dirent { size_t size; };
struct fs_file_t { bool tail; };
static bool aster_storage_mounted(void) { seen = 0; return mounted; }
static void fs_file_t_init(struct fs_file_t *f) { f->tail = false; }
static int fs_stat(const char *path, struct fs_dirent *st) {
    static const unsigned required[] = {12, 14, 16, 18, 20, 24, 28, 32, 40, 48};
    char expected[64];
    assert(seen < sizeof(required) / sizeof(required[0]));
    snprintf(expected, sizeof(expected), "/fonts/ui_%u.cpfont", required[seen]);
    assert(!strcmp(path, expected));
    st->size = 96;
    return (int)seen++ == missing ? -ENOENT : 0;
}
static int fs_open(struct fs_file_t *f, const char *path, int mode) {
    assert(!f->tail && path && mode == FS_O_READ && !opened);
    ++opened;
    return 0;
}
static int fs_close(struct fs_file_t *f) { assert(f && opened == 1); --opened; return 0; }
static int fs_seek(struct fs_file_t *f, size_t offset, int mode) {
    assert(offset == 76 && mode == FS_SEEK_SET);
    f->tail = true;
    return broken == 3 ? -EIO : 0;
}
static int aster_fs_read_safe(struct fs_file_t *f, uint8_t *buf, size_t n) {
    memset(buf, 0, n);
    if (!f->tail) {
        assert(n == 64);
        memcpy(buf, "CPFONT", 6);
        buf[8] = broken == 1 ? 3 : 4;
        buf[12] = buf[36] = buf[40] = 1;
        buf[56] = 64;
        return broken == 2 ? 63 : 64;
    }
    assert(n == 16);
    buf[8] = broken == 4 ? 5 : 4;
    return broken == 5 ? 15 : 16;
}
typedef struct { bool has_aot, aot_skip, abi_compatible; } aster_app_rec_t;
static aster_app_rec_t store = {true, false, true};
static void *aster_psram_alloc(size_t size) { return allocation_fails ? NULL : malloc(size); }
static void aster_psram_free(void *p) { free(p); }
static bool aster_app_mgr_find_snapshot(const char *id, aster_app_rec_t *rec) {
    assert(!strcmp(id, "aster.store") && seen == 10 && !opened);
    ++lookups;
    *rec = store;
    return installed;
}
static int aster_app_mgr_install(const char *path) {
    assert(!strcmp(path, "/setup/store.ast") && last_phase == ASTER_SETUP_INSTALL);
    return 0;
}
static int fs_unlink(const char *path) { assert(!strcmp(path, "/setup/store.ast")); return 0; }
static int aster_kv_get(const char *ns, const char *key, uint8_t *p, size_t n, size_t *length) {
    assert(!strcmp(ns, "aster.setup") && !strcmp(key, "pending") && p && n == 1);
    *length = pending_length;
    return pending_rc;
}
static int aster_kv_set(const char *ns, const char *key, const char *data, size_t n) {
    assert(!strcmp(ns, "aster.setup") && !strcmp(key, "server") && data && n);
    ++writes;
    return 0;
}
static int aster_app_kv_set(const char *ns, const char *key, const char *data, size_t n) {
    assert(!strcmp(ns, "aster.store") && !strcmp(key, "store.url") && data && n == strlen(data)+1);
    ++writes;
    return 0;
}
static int aster_kv_delete(const char *ns, const char *key) {
    assert(!strcmp(ns, "aster.setup") && !strcmp(key, "pending"));
    ++deletes;
    return 0;
}
'''

CASES = r'''
int main(void) {
    /* A saved source must not trigger recovery solely for a missing Store. */
    source_boot = true;
    startup();
    assert(seen == 10 && !opened && !writes && !deletes);
    assert(needs_setup == !OPTIONAL && lookups == !OPTIONAL);
    assert((last_phase == ASTER_SETUP_DONE) == OPTIONAL);
    installed = true;
    assert(healthy());
    for (missing = 0; missing < 10; ++missing)
        assert(!healthy() && !opened);
    missing = -1;
    for (broken = 1; broken <= 5; ++broken)
        assert(!healthy() && !opened);
    broken = 0;
    mounted = false;
    assert(!healthy());
    mounted = true;

    /* Even a truncated marker or a failed lookup blocks automatic startup. */
    pending_rc = 0;
    assert(!healthy());
    pending_length = 1;
    assert(!healthy());
    pending_rc = -EIO;
    assert(!healthy());
    pending_rc = -ENOENT;
    forced_boot = true;
    needs_setup = last_phase = 0;
    startup();
    assert(needs_setup == 1 && !last_phase && !forced_boot);

    /* No manual or downloaded setup may commit on fonts alone. */
    installed = false;
    assert(offline_commit() == -ENOEXEC && finish_install() == -ENOEXEC);
    installed = true;
    store.has_aot = false;
    assert(finish_install() == -ENOEXEC);
    store.has_aot = store.aot_skip = true;
    assert(finish_install() == -ENOEXEC);
    store.aot_skip = false;
    store.abi_compatible = false;
    assert(healthy() == OPTIONAL);
    assert(offline_commit() == -ENOEXEC && finish_install() == -ENOEXEC);
    store.abi_compatible = true;
    allocation_fails = true;
    assert(finish_install() == -ENOEXEC);
    allocation_fails = false;
    missing = 9;
    assert(finish_install() == -ENOEXEC && !deletes && !writes);
    missing = -1;
    assert(!finish_install() && deletes == 1 && writes == 2);
    assert(!offline_commit() && deletes == 2 && !opened);
}
'''


if __name__ == '__main__':
    unittest.main()
