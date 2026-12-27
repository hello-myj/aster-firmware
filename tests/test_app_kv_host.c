/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <aster/error.h>
#include "aster_kv.h"
#include "aster_storage.h"
#include "aster_perms.h"
#include "mkdir.inc"

static uint8_t memory[2048];
typedef struct { const char *id; bool permitted; } aster_app_ctx_t;
typedef aster_app_ctx_t *wasm_exec_env_t;
typedef aster_app_ctx_t *wasm_module_inst_t;
static aster_app_ctx_t app = {.permitted = true};
#define wasm_runtime_get_module_inst(env) (env)
#define wasm_runtime_addr_app_to_native(inst, off) (memory + (off))
static bool wasm_runtime_get_app_addr_range(wasm_module_inst_t inst, uint32_t off,
                                           uint64_t *start, uint64_t *end)
{
    if (!inst || off >= sizeof(memory))
        return false;
    if (start)
        *start = 0;
    *end = sizeof(memory);
    return true;
}

#if IDF_BRIDGE
#define aster_idf_app_identity() app.id
#define aster_idf_has_permission(bit) (app.permitted && (bit) == ASTER_PERM_KV)
#else
#define wasm_runtime_validate_app_addr(inst, off, len) ((uint64_t)(off) + (len) <= sizeof(memory))
#define ctx_of(env) (env)
#define aster_ctx_perm(ctx, bit) ((ctx)->permitted && (bit) == ASTER_PERM_KV)
#define kv_set n_kv_set
#define kv_get n_kv_get
#define kv_delete n_kv_delete
#endif
#include "bridge.inc"

enum { OK, SHORT_READ, SHORT_WRITE, BAD_CLOSE };
static int fault;
int __real_fs_close(struct fs_file_t *);
int __real_aster_fs_read_safe(struct fs_file_t *, void *, size_t);
int __real_aster_fs_write_safe(struct fs_file_t *, const void *, size_t);
int __wrap_fs_close(struct fs_file_t *f)
{
    int rc = __real_fs_close(f);
    return fault == BAD_CLOSE ? -EIO : rc;
}
int __wrap_aster_fs_read_safe(struct fs_file_t *f, void *p, size_t n)
{
    return __real_aster_fs_read_safe(f, p, fault == SHORT_READ && n ? n - 1 : n);
}
int __wrap_aster_fs_write_safe(struct fs_file_t *f, const void *p, size_t n)
{
    return __real_aster_fs_write_safe(f, p, fault == SHORT_WRITE && n ? n - 1 : n);
}

static void owner(const char *id)
{
    char path[128];
    snprintf(path, sizeof(path), ASTER_APPS_DIR "/%s", id);
    assert(!aster_storage_mkdir_p(path));
    app.id = id;
}

static int put(const char *key, const char *value)
{
    strcpy((char *)memory + 16, key);
    strcpy((char *)memory + 100, value);
    return kv_set(&app, 16, strlen(key), 100, strlen(value));
}

static void expect(const char *key, const char *value)
{
    strcpy((char *)memory + 16, key);
    int size = value ? (int)strlen(value) : ASTER_ENOENT;
    assert(kv_get(&app, 16, UINT32_MAX, 0, 0) == size);
    assert(kv_get(&app, 16, strlen(key), 128, 64) == size);
    if (value)
        assert(!memcmp(memory + 128, value, size));
}

int main(void)
{
    assert(!aster_storage_mkdir_p(ASTER_KV_DIR));
    assert(!aster_storage_mkdir_p(ASTER_APPS_DIR));
    assert(!aster_kv_set("aster.setup", "pending", "S", 1));
    assert(!aster_kv_set("aster.goldminer", "party.save", "old", 3));
    assert(!aster_kv_set("aster.store", "store.url", "legacy", 6));

    owner("aster.goldminer");
    if (!IDF_BRIDGE)
        expect("party.save", NULL);
    else
        expect("party.save", "parent"); /* Reopen the Zephyr bridge's data. */
    assert(!put("party.save", "parent"));
    owner("aster.goldminer.party");
    expect("save", NULL);
    assert(!put("save", "child"));
    expect("save", "child");
    assert(!kv_delete(&app, 16, 4) && !kv_delete(&app, 16, 4));
    expect("save", NULL);
    owner("aster.goldminer");
    expect("party.save", "parent");
    memset(memory + 128, 0, 4);
    assert(kv_get(&app, 16, 10, 128, 2) == 6 && !memcmp(memory + 128, "pa\0", 3));

    owner("aster");
    expect("setup.pending", NULL);
    assert(!put("setup.pending", "guest") && !kv_delete(&app, 16, UINT32_MAX));
    owner("aster.store");
    expect("store.url", NULL);
    assert(!aster_app_kv_set(app.id, "store.url", "seed", 4));
    static unsigned char limit[ASTER_APP_KV_VALUE_MAX + 1];
    assert(!aster_app_kv_set(app.id, "limit", limit, sizeof(limit) - 1));
    assert(aster_app_kv_set(app.id, "limit", limit, sizeof(limit)) == -EINVAL);
    size_t actual = 0;
    assert(!aster_app_kv_get(app.id, "limit", NULL, 0, &actual));
    assert(actual == ASTER_APP_KV_VALUE_MAX);
    assert(!aster_app_kv_delete(app.id, "limit"));
    expect("store.url", "seed");
    assert(!kv_delete(&app, 16, UINT32_MAX));
    expect("store.url", NULL);
    char val[16];
    size_t n;
    assert(!aster_kv_get("aster.setup", "pending", val, sizeof val, &n) && n == 1 && val[0] == 'S');
    assert(!aster_kv_get("aster.goldminer", "party.save", val, sizeof val, &n) && n == 3 && !memcmp(val, "old", 3));
    assert(!aster_kv_get("aster.store", "store.url", val, sizeof val, &n) && n == 6 && !memcmp(val, "legacy", 6));

    owner("Example.Game");
    assert(!put("Save", "mixed"));
    owner("example.game");
    assert(!put("Save", "one") && !put("save", "two"));
    assert(!put("save.", "three") && !put("save ", "four"));
    expect("Save", "one");
    expect("save", "two");
    expect("save.", "three");
    expect("save ", "four");
    owner("Example.Game");
    expect("Save", "mixed");

    char longest_id[64], longest_key[50];
    memset(longest_id, 'A', 63);
    longest_id[63] = 0;
    memset(longest_key, 'z', 49);
    longest_key[49] = 0;
    owner(longest_id);
    assert(put(longest_key, "bad") == ASTER_EINVAL);
    assert(kv_get(&app, 16, UINT32_MAX, 128, 2) == ASTER_EINVAL);
    longest_key[48] = 0;
    assert(!put(longest_key, "max"));
    expect(longest_key, "max");
    assert(!kv_set(&app, 16, UINT32_MAX, 0, 0));
    expect(longest_key, "");
    memcpy(memory + 16, "save\0x", 6);
    assert(kv_set(&app, 16, 6, 100, 1) == ASTER_EINVAL);
    assert(kv_get(&app, 16, 6, 128, 1) == ASTER_EINVAL);
    assert(kv_delete(&app, 16, 6) == ASTER_EINVAL);
    memset(memory + sizeof(memory) - 8, 'x', 8);
    assert(kv_delete(&app, sizeof(memory) - 8, UINT32_MAX) == ASTER_EINVAL);
    assert(kv_get(&app, 16, 4, UINT32_MAX, 2) == ASTER_EINVAL);
    app.permitted = false;
    assert(put("a", "denied") == ASTER_EPERM);
    assert(kv_get(&app, 16, 1, 0, 0) == ASTER_EPERM && kv_delete(&app, 16, 1) == ASTER_EPERM);
    app.permitted = true;

    const char *bad_keys[] = {"", ".", "..", "../escape", "a/b", "a\\b", "a:b"};
    for (size_t i = 0; i < sizeof(bad_keys)/sizeof(*bad_keys); i++)
        assert(put(bad_keys[i], "bad") == ASTER_EINVAL);
    const char *bad_ids[] = {"", ".", "..", "app/..", "app.", "app..child", "__other",
                             "A~1", "app:data", "app\\a", "app ", NULL};
    for (size_t i = 0; i < sizeof(bad_ids)/sizeof(*bad_ids); i++)
        assert(aster_app_kv_set(bad_ids[i], "k", "bad", 3) == -EINVAL);
    assert(aster_app_kv_set("absent", "k", "bad", 3) == -ENOENT);
    app.id = "__diagnostic";
    assert(!put("key", "diagnostic"));
    expect("key", "diagnostic");
    fault = SHORT_READ;
    assert(kv_get(&app, 16, 3, 128, 16) == ASTER_EIO);
    fault = SHORT_WRITE;
    assert(put("key", "short") == ASTER_EIO);
    fault = BAD_CLOSE;
    assert(put("key", "close") == ASTER_EIO);
    fault = OK;
    return 0;
}
