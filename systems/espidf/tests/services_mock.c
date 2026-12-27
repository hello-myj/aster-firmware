/* SPDX-License-Identifier: MIT */
#include "aster_idf_runtime.h"
#include "aster_storage.h"
#include "aster_perms.h"
#include "aster_app_mgr.h"
#include "aster_kv.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 6 || aster_storage_init())
        return 2;
    if (aster_app_mgr_init() || aster_app_mgr_install(argv[2]) || aster_app_mgr_install(argv[3]))
        return 3;
    if (aster_app_mgr_count() != 2 || aster_app_mgr_scan() != 2)
        return 5;
    aster_idf_clear_stop();
    if (aster_idf_run_installed(argv[1], &(aster_launch_transfer_t){.id = "test.denied"}, 0))
        return 4;
    for (unsigned i = 0; i < 12; i++) {
        aster_idf_clear_stop();
        aster_app_mgr_set_state("test.services", ASTER_APP_STATE_RUNNING, 0);
        int r = aster_idf_run_installed(argv[1], &(aster_launch_transfer_t){.id = "test.services"},
                                        ASTER_PERM_FS | ASTER_PERM_KV | ASTER_PERM_APPMGR);
        aster_app_mgr_set_state("test.services", ASTER_APP_STATE_STOPPED, 0);
        if (r) {
            fprintf(stderr, "services run %u failed: %d\n", i, r);
            return 1;
        }
        aster_launch_transfer_t next;
        if (!aster_idf_take_handoff(&next) || strcmp(next.id, "test.next"))
            return 6;
    }
    aster_app_rec_t rec;
    if (!aster_app_mgr_find_snapshot("test.next", &rec) || !rec.generation)
        return 7;
    uint32_t before = rec.generation;
    if (aster_app_mgr_install(argv[4]) || aster_app_mgr_scan() != 2)
        return 7;
    if (!aster_app_mgr_find_snapshot("test.services", &rec) || rec.code_slot != 1 ||
        rec.generation == before)
        return 8;
    struct fs_dirent st;
    if (fs_stat("/SD:/aster/apps/test.services/data/value", &st) || st.size != 6)
        return 9;
    puts(
        "PASS WASM permissions/FS/KV/timers, app handoff, portable package install/recovery/upgrade and cleanup");
    aster_launch_transfer_t request = {.id = "test.services"};
    if (aster_idf_run_installed(argv[5], &request, rec.perm_mask) == 0 ||
        aster_idf_take_handoff(&request))
        return 10;
    for (unsigned i = 0; i < 5; i++) {
        const char *id = i % 2 ? "test.next" : "test.services";
        if (strcmp(request.id, id) || request.message.kind != i ||
            !aster_app_mgr_find_snapshot(id, &rec) ||
            (i && request.generation != rec.generation))
            return 11;
        aster_app_mgr_set_state(id, ASTER_APP_STATE_RUNNING, 0);
        int result = aster_idf_run_installed(argv[i % 2 ? 3 : 4], &request, rec.perm_mask);
        aster_app_mgr_set_state(id, ASTER_APP_STATE_STOPPED, 0);
        if (result || aster_idf_take_handoff(&request) != (i < 4))
            return 12;
    }
    puts("PASS installed WASM file -> IPC -> IME request -> reply, reject-init cancellation");
    /* Re-enter through the exact installed slot after clearing private data.
     * The upgraded program starts a file handoff, unlike the original guest. */
    if (!aster_app_mgr_find_snapshot("test.services", &rec) || rec.code_slot != 1 ||
        aster_app_kv_set(rec.id, "saved", "old", 3))
        return 13;
    before = rec.generation;
    if (aster_app_mgr_clear_data(rec.id, before) ||
        fs_stat("/SD:/aster/apps/test.services/data/value", &st) != -ENOENT ||
        aster_app_kv_get(rec.id, "saved", NULL, 0, NULL) != -ENOENT ||
        aster_app_mgr_count() != 2 || !aster_app_mgr_find_snapshot("test.services", &rec) ||
        rec.code_slot != 1 || rec.generation != before)
        return 14;
    aster_idf_clear_stop();
    const char *volume = getenv("ASTER_TEST_SD_ROOT");
    char dir[128], installed[512];
    if (!volume || aster_storage_app_code_dir(dir, sizeof(dir), rec.id) ||
        strncmp(dir, "/SD:/", 5))
        return 15;
    int n = snprintf(installed, sizeof(installed), "%s%s/app.wasm", volume, dir + 4);
    if (n < 0 || n >= (int)sizeof(installed))
        return 16;
    request = (aster_launch_transfer_t){.id = "test.services", .generation = before};
    aster_app_mgr_set_state(rec.id, ASTER_APP_STATE_RUNNING, 0);
    int result = aster_idf_run_installed(installed, &request, rec.perm_mask);
    aster_app_mgr_set_state(rec.id, ASTER_APP_STATE_STOPPED, 0);
    if (result || !aster_idf_take_handoff(&request) || strcmp(request.id, "test.next") ||
        request.message.kind != ASTER_LAUNCH_FILE || aster_app_kv_set(rec.id, "saved", "new", 3))
        return 17;
    puts("PASS clear private data, keep code and relaunch installed WASM");
    return 0;
}
