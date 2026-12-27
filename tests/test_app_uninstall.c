/* SPDX-License-Identifier: MIT */
/* Included by test_app_uninstall.py after the real manager and host FS. */
#define ID "test.app"
#define BASE ASTER_APPS_DIR "/" ID
#define RECEIPT REMOVED_DIR "/" ID "/manifest.json"
#define MANIFEST "{\"format\":1,\"id\":\"" ID "\",\"installed\":1,\"aot\":1}"

static void put(const char *path, const void *data, size_t size)
{
    char dir[512];
    assert(strlen(path) < sizeof(dir));
    strcpy(dir, path);
    *strrchr(dir, '/') = 0;
    assert(!aster_storage_mkdir_p(dir));
    FILE *file = fopen(path, "wb");
    assert(file && fwrite(data, 1, size, file) == size && !fclose(file));
}
#define PUT(path, value) put(path, value, sizeof(value) - 1)
#define EXISTS(path) (access(path, F_OK) == 0)

static void install(int slot)
{
    char dir[128], path[160];
    assert(!aster_versions_dir(dir, sizeof(dir), BASE, slot));
    snprintf(path, sizeof(path), "%s/manifest.json", dir);
    PUT(path, MANIFEST);
    snprintf(path, sizeof(path), "%s/package.ast", dir);
    PUT(path, "ASTP0000");
    snprintf(path, sizeof(path), "%s/app.wasm", dir);
    PUT(path, "\0asm0000");
    snprintf(path, sizeof(path), "%s/app.aot", dir);
    PUT(path, "\0aot0000");
    snprintf(path, sizeof(path), "%s/icon.bin", dir);
    PUT(path, "app-icon");
    snprintf(path, sizeof(path), "%s/assets/sub/asset", dir);
    PUT(path, "asset");
    if (slot >= 0) {
        uint32_t crc;
        uint8_t record[ASTER_VERSION_RECORD_SIZE];
        assert(!aster_versions_manifest_crc(dir, &crc));
        aster_versions_record(record, slot, slot + 1, crc);
        snprintf(path, sizeof(path), BASE "/.active%d", slot);
        put(path, record, sizeof(record));
    }
}

static const char *const unrelated[] = {
    ASTER_DIR "/system/kv/" ID ".progress",
    ASTER_DIR "/system/kv/" ID ".child.progress",
    BASE ".child/data/save", BASE ".child/kv/key",
    BASE "/notes", BASE "/unknown/file", "sd/public/save",
};

static const char *const private_data[] = {
    BASE "/data/folder/level/save", BASE "/cache/video", BASE "/kv/abcdef",
};

static void setup(int selected)
{
    char path[] = "case.XXXXXX";
    assert(mkdtemp(path) && !chdir(path));
    for (int i = -1; i <= selected; ++i)
        install(i);
    for (size_t i = 0; i < ARRAY_SIZE(unrelated); ++i)
        PUT(unrelated[i], "foreign");
    for (size_t i = 0; i < ARRAY_SIZE(private_data); ++i)
        PUT(private_data[i], "private");
    assert(aster_app_mgr_init() == 1 && recs[0].code_slot == selected);
    operation_count = 0;
}

static void check_private(bool kept)
{
    for (size_t i = 0; i < ARRAY_SIZE(private_data); ++i)
        assert(EXISTS(private_data[i]) == kept);
}

static void done(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(unrelated); ++i)
        assert(EXISTS(unrelated[i]));
    assert(!files_lock && !reg_lock && !leases && opens == closes);
    assert(!chdir(".."));
}

static void check_removed(void)
{
    assert(!aster_app_mgr_count() && !aster_app_mgr_scan());
    assert(!EXISTS(BASE "/.active0") && !EXISTS(BASE "/.active1"));
    assert(!EXISTS(BASE "/.v0") && !EXISTS(BASE "/.v1"));
    assert(!EXISTS(BASE "/manifest.json") && !EXISTS(BASE "/package.ast"));
    assert(!EXISTS(BASE "/app.wasm") && !EXISTS(BASE "/app.aot") && !EXISTS(BASE "/assets"));
}

static void check_program(int slot)
{
    assert(aster_app_mgr_count() == 1 && !strcmp(recs[0].id, ID) && recs[0].code_slot == slot);
    assert(!EXISTS(RECEIPT) && EXISTS(BASE "/data"));
    for (int i = -1; i <= slot; ++i) {
        char dir[128], path[160];
        assert(!aster_versions_dir(dir, sizeof(dir), BASE, i));
        static const char *const files[] = {
            "package.ast", "app.wasm", "app.aot", "assets/sub/asset", "icon.bin", "manifest.json"
        };
        for (size_t j = 0; j < ARRAY_SIZE(files); ++j) {
            snprintf(path, sizeof(path), "%s/%s", dir, files[j]);
            assert(EXISTS(path));
        }
        if (i >= 0) {
            snprintf(path, sizeof(path), BASE "/.active%d", i);
            assert(EXISTS(path));
        }
    }
}

static void clear_only(void)
{
    for (int slot = -1; slot <= 1; ++slot) {
        setup(slot);
        uint32_t generation = recs[0].generation;
        assert(aster_app_mgr_clear_data(ID, generation + 1) == ASTER_ESTATE);
        assert(aster_app_mgr_clear_data(ID ".child", 0) == ASTER_ENOENT);
        assert(aster_app_mgr_clear_data("Test.App", 0) != ASTER_OK);
        assert(aster_app_mgr_clear_data(ID ".", 0) == ASTER_EINVAL);
        assert(aster_app_mgr_clear_data(NULL, 0) == ASTER_EINVAL);
        sleeping = true;
        assert(aster_app_mgr_clear_data(ID, 0) == ASTER_EBUSY);
        sleeping = false;
        strcpy(pending_install.owner, ID);
        assert(aster_app_mgr_clear_data(ID, 0) == ASTER_EBUSY);
        pending_install.owner[0] = 0;
        recs[0].state = ASTER_APP_STATE_RUNNING;
        assert(aster_app_mgr_clear_data(ID, generation) == ASTER_EBUSY);
        recs[0].state = ASTER_APP_STATE_PAUSED;
        assert(aster_app_mgr_clear_data(ID, generation) == ASTER_EBUSY);
        check_private(true);
        recs[0].state = ASTER_APP_STATE_CRASHED;
        fail_op = "unlink";
        fail_path = "level/save";
        assert(aster_app_mgr_clear_data(ID, generation) == ASTER_EIO);
        check_program(slot);
        fail_op = NULL;
        assert(!aster_app_mgr_clear_data(recs[0].id, generation));
        check_private(false);
        check_program(slot);
        assert(recs[0].generation == generation);
        assert(!aster_app_mgr_clear_data(ID, 0));
        assert(aster_app_mgr_scan() == 1);
        check_program(slot);
        PUT(BASE "/data/new", "new");
        assert(aster_app_mgr_clear_data(ID, generation) == ASTER_ESTATE);
        assert(EXISTS(BASE "/data/new"));
        assert(!aster_app_mgr_clear_data(ID, recs[0].generation));
        assert(!EXISTS(BASE "/data/new"));
        done();
    }
    setup(-1);
    PUT(BASE "/manifest.json", "{\"format\":1,\"installed\":1,\"id\":\"test.foreign\"}");
    assert(aster_app_mgr_clear_data(ID, 0) == ASTER_ECORRUPT);
    check_private(true);
    done();
}

static void guards(void)
{
    setup(1);
    const char *bad[] = {NULL, "", ".", "..", "test..app", ID ".", ID " ", ID "/child",
                         "bad\\path", "sd:" ID,
                         "1234567890123456789012345678901234567890123456789012345678901234"};
    for (size_t i = 0; i < ARRAY_SIZE(bad); ++i)
        assert(aster_app_mgr_uninstall_ex(bad[i], true, 0) == ASTER_EINVAL);
    assert(aster_app_mgr_uninstall_ex("Test.App", true, 0) == ASTER_EINVAL);
    assert(aster_app_mgr_uninstall_ex(ID ".child", true, 0) == ASTER_ENOENT);
    assert(aster_app_mgr_uninstall_ex(ID, true, recs[0].generation + 1) == ASTER_ESTATE);
    sleeping = true;
    assert(aster_app_mgr_uninstall(ID) == ASTER_EBUSY);
    sleeping = false;
    strcpy(pending_install.owner, ID);
    assert(aster_app_mgr_uninstall(ID) == ASTER_EBUSY);
    pending_install.owner[0] = 0;
    recs[0].state = ASTER_APP_STATE_RUNNING;
    assert(aster_app_mgr_uninstall(ID) == ASTER_EBUSY);
    recs[0].state = ASTER_APP_STATE_PAUSED;
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_EBUSY);
    check_private(true);
    assert(EXISTS(BASE "/.active0") && EXISTS(BASE "/.active1") && !EXISTS(RECEIPT));
    recs[0].state = ASTER_APP_STATE_CRASHED;
    assert(!aster_app_mgr_uninstall_ex(ID, true, recs[0].generation));
    check_removed();
    check_private(false);
    done();
}

static void identities(void)
{
    setup(-1);
    assert(!aster_app_mgr_check_directory(BASE, ID));
    assert(aster_app_mgr_check_directory(NULL, ID) == ASTER_EINVAL);
    assert(aster_app_mgr_check_directory(BASE, NULL) == ASTER_EINVAL);
    assert(aster_app_mgr_check_directory(BASE, "missing") == ASTER_EINVAL);
    assert(aster_app_mgr_check_directory(ASTER_APPS_DIR "/missing", "missing") == ASTER_ENOENT);
    assert(aster_app_mgr_check_directory(ASTER_APPS_DIR "/Test.App", "Test.App") == ASTER_EINVAL);
    assert(aster_app_mgr_check_directory(BASE ".", ID ".") == ASTER_EINVAL);
    PUT(BASE "./manifest.json", "{\"id\":\"" ID ".\"}");
    PUT(BASE "./app.wasm", "\0asm0000");
    const char *bad[] = {
        "{\"format\":1,\"installed\":1}",
        "{\"format\":1,\"installed\":1,\"id\":\"Test.App\"}",
        "{\"format\":1,\"installed\":1,\"id\":\"test.\\app\"}",
        "{\"format\":1,\"installed\":1,\"id\":\"" ID "\",\"id\":\"" ID "\"}",
    };
    for (size_t i = 0; i < ARRAY_SIZE(bad); ++i) {
        put(BASE "/manifest.json", bad[i], strlen(bad[i]));
        assert(aster_app_mgr_scan() == 0);
        assert(aster_app_mgr_uninstall_ex(ID, true, 0) != ASTER_OK);
        assert(!EXISTS(RECEIPT));
        check_private(true);
    }
    PUT(BASE "/manifest.json", MANIFEST);
    assert(aster_app_mgr_scan() == 1 && !strcmp(recs[0].id, ID));
    PUT(BASE "/manifest.json", "{\"format\":1,\"installed\":1,\"id\":\"Test.App\"}");
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_ECORRUPT);
    check_private(true);
    done();
}

static void reinstall(void)
{
    setup(1);
    uint32_t old = recs[0].generation;
    assert(!aster_app_mgr_uninstall(ID));
    PUT(BASE "/.v0/" ASTER_INSTALL_MARKER, "new install");
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_ESTATE);
    assert(!unlink(BASE "/.v0/" ASTER_INSTALL_MARKER));
    install(0);
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_ESTATE);
    assert(aster_app_mgr_scan() == 1);
    assert(aster_app_mgr_uninstall_ex(ID, true, old) == ASTER_ESTATE);
    assert(EXISTS(BASE "/.active0"));
    check_private(true);
    assert(!aster_app_mgr_uninstall_ex(ID, true, recs[0].generation));
    check_private(false);
    done();
}

static void failures(void)
{
    setup(1);
    fail_path = "directory";
    fail_op = "readdir";
    assert(aster_app_mgr_uninstall(ID) == ASTER_EIO);
    fail_op = "closedir";
    assert(aster_app_mgr_uninstall(ID) == ASTER_EIO);
    fail_op = "rename";
    fail_path = "manifest.json";
    assert(aster_app_mgr_uninstall(ID) == ASTER_EIO);
    assert(aster_app_mgr_scan() == 1 && recs[0].code_slot == 1);
    fail_op = "unlink";
    fail_path = "app.wasm";
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_EIO);
    assert(aster_app_mgr_scan() == 0 && EXISTS(RECEIPT));
    check_private(true);
    fail_op = "read";
    fail_path = RECEIPT;
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_EIO);
    fail_op = NULL;
    PUT(RECEIPT, "{\"format\":1,\"id\":\"test.app.child\",\"installed\":1}");
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_ECORRUPT);
    check_private(true);
    PUT(RECEIPT, MANIFEST);
    char path[270] = BASE "/data/";
    memset(path + strlen(path), 'x', 256 - strlen(path));
    path[256] = 0;
    PUT(path, "long");
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_EIO);
    assert(EXISTS(path) && !unlink(path));
    PUT(BASE "/data/..\\other", "bad");
    assert(aster_app_mgr_uninstall_ex(ID, true, 0) == ASTER_EIO);
    assert(!unlink(BASE "/data/..\\other"));
    assert(!aster_app_mgr_uninstall_ex(ID, true, 0));
    check_private(false);
    done();
}

/* Exit after every filesystem operation. On restart the only visible app
 * must be the selected version, or none; never the inactive or flat copy. */
static void interruptions(bool only_data)
{
    setup(1);
    assert(!(only_data ? aster_app_mgr_clear_data(ID, 0) : aster_app_mgr_uninstall_ex(ID, true, 0)));
    unsigned operations = operation_count;
    done();
    for (unsigned i = 1; i <= operations; ++i) {
        setup(1);
        pid_t child = fork();
        assert(child >= 0);
        if (!child) {
            crash_at = i;
            if (only_data)
                aster_app_mgr_clear_data(ID, 0);
            else
                aster_app_mgr_uninstall_ex(ID, true, 0);
            _exit(23);
        }
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 77);
        if (only_data) {
            assert(aster_app_mgr_init() == 1);
            check_program(1);
            assert(!aster_app_mgr_clear_data(ID, recs[0].generation));
            check_private(false);
            check_program(1);
            done();
            continue;
        }
        if (aster_app_mgr_init()) {
            assert(recs[0].code_slot == 1);
            check_private(true);
        }
        int r = aster_app_mgr_uninstall_ex(ID, true, 0);
        assert(!r || r == ASTER_ENOENT);
        check_removed();
        check_private(false);
        done();
    }
}

int main(void)
{
    for (int i = -1; i <= 1; ++i) {
        setup(i);
        assert(!aster_app_mgr_uninstall(recs[0].id));
        check_removed();
        check_private(true);
        assert(EXISTS(RECEIPT));
        assert(!aster_app_mgr_uninstall_ex(ID, true, 0));
        check_private(false);
        assert(!EXISTS(RECEIPT));
        done();
    }
    guards();
    identities();
    reinstall();
    failures();
    clear_only();
    interruptions(false);
    interruptions(true);
    return 0;
}
