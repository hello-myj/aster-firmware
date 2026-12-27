"""Exercise the Zephyr guest directory cursor under transient storage faults."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class StorageStatus(unittest.TestCase):
    def test_failure_is_not_missing_or_end_of_directory(self):
        src = (ROOT / "systems/zephyr/runtime/aster_native.c").read_text()
        code = r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "aster_storage.h"
#include <aster/fs.h>
#define ASTER_FILE_MAX 2
typedef struct {bool allowed;} aster_app_ctx_t;
typedef aster_app_ctx_t *wasm_exec_env_t;
#define ctx_of(env) (env)
#define aster_ctx_perm(ctx,perm) ((ctx)->allowed)
#define k_malloc malloc
#define k_free free
static unsigned char mem[256];
static int open_err, read_err, close_err, reads, closes;
static uint8_t *buf(wasm_exec_env_t env, uint32_t off, uint32_t n) {
    return env && off && off < sizeof(mem) && n <= sizeof(mem)-off ? mem+off : NULL;
}
static int app_str(wasm_exec_env_t env,uint32_t off,uint32_t n,char *p,size_t cap) {
    (void)env; (void)off; (void)n; (void)cap; strcpy(p, "/data/resources"); return 0;
}
static int sandbox_map(aster_app_ctx_t *ctx,const char *p,char *dst,size_t cap) {
    (void)ctx; (void)cap; strcpy(dst, p); return 0;
}
int fs_opendir(struct fs_dir_t *d, const char *p) {
    assert(d && !strcmp(p,"/data/resources")); return open_err;
}
int fs_readdir(struct fs_dir_t *d, struct fs_dirent *entry) {
    assert(d); if (read_err) return read_err;
    ++reads;
    strcpy(entry->name,reads==1 ? "." : reads==2 ? ".." : reads==3 ? "resources" : "");
    entry->type=FS_DIR_ENTRY_DIR;
    return 0;
}
int fs_closedir(struct fs_dir_t *d) { assert(d); ++closes; return close_err; }
''' + src[src.index('static int handle_index('):src.index('/* ============ system ============')] + \
               src[src.index('/* ---- dir cursors'):src.index('/* ============ img (')] + r'''
int main(void) {
    aster_app_ctx_t owner={true}, other={true};
    for (int e=0; e<4; ++e) {
        const int faults[]={-ENOENT,-EIO,-ENOSPC,-EACCES};
        const int want[]={ASTER_ENOENT,ASTER_EIO,ASTER_ENOSPC,ASTER_EPERM};
        open_err=faults[e];
        assert(n_fs_opendir(&owner,1,1,8)==want[e]);
    }
    open_err=0;
    assert(n_fs_opendir(&owner,1,1,9)==0);
    uint32_t h,flag;
    memcpy(&h,mem+9,4);
    assert(n_fs_dir_next(&other,h,24,32,81)==ASTER_EBADF);
    assert(n_fs_dir_next(&owner,h,24,0,81)==ASTER_EINVAL);
    assert(n_fs_dir_next(&owner,h,24,32,255)==ASTER_EINVAL);
    read_err=-EIO;
    assert(n_fs_dir_next(&owner,h,24,32,81)==ASTER_EIO && reads==0);
    read_err=0;
    assert(n_fs_dir_next(&owner,h,24,4,81)==ASTER_EMSGSIZE && reads==3);
    assert(n_fs_dir_next(&owner,h,24,32,81)==9 && reads==3);
    memcpy(&flag,mem+81,4);
    assert(flag==1 && !strcmp((char *)mem+24,"resources"));
    assert(n_fs_dir_next(&owner,h,24,32,81)==0 && reads==4);
    close_err=-EIO;
    assert(n_fs_closedir(&owner,h)==ASTER_EIO && closes==1);
    assert(n_fs_closedir(&owner,h)==ASTER_EBADF && closes==1);
    assert(!dir_slots[0].owner && !dir_slots[0].d);
    assert(aster_fs_result(37)==37 && aster_fs_result(-1234)==ASTER_EIO);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / "cursor"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie",
                            "-I", ROOT/"systems/espidf/components/aster_render/compat",
                            "-I", ROOT/"systems/zephyr/services", "-I", ROOT/"contract/include",
                            "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=5)
