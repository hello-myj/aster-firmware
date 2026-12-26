/* SPDX-License-Identifier: MIT */
#include "files.h"
#include "aster_idf_runtime.h"
#include "aster_app_mgr.h"
#include "aster_perms.h"
#include <aster/aster.h>
#include <string.h>
#include <stdio.h>
#include "services.h"

static aster_launch_state_t launch_state;
static bool install_queued;
#define LAUNCH_STATE(env) (&launch_state)
#define LAUNCH_CAN(env, mask) aster_idf_has_permission(mask)
#define LAUNCH_ID(env) ((void)(env), aster_idf_app_identity())
#define LAUNCH_BUSY(env) (install_queued || aster_idf_exit_pending())
#define LAUNCH_EXIT(env) aster_idf_exit_current(0)
#include "../../../shared/port/launch.inc"

static int32_t count(wasm_exec_env_t env)
{
    (void)env;
    return aster_idf_has_permission(ASTER_PERM_APPMGR) ? aster_app_mgr_count() : ASTER_EPERM;
}

static int32_t list(wasm_exec_env_t env, uint32_t index, uint32_t off, uint32_t size)
{
    if (!aster_idf_has_permission(ASTER_PERM_APPMGR))
        return ASTER_EPERM;
    if (size < 8)
        return ASTER_EINVAL;
    size_t n = size < sizeof(aster_app_info_t) ? size : sizeof(aster_app_info_t);
    void *dst = svc_span(env, off, n);
    if (!dst || index >= ASTER_APP_MAX_RECS)
        return ASTER_EINVAL;
    aster_app_rec_t rec;
    if (!aster_app_mgr_snapshot((int)index, &rec))
        return ASTER_EINVAL;
    aster_app_info_t info = {.size = sizeof(info),
                             .version = 2,
                             .state = rec.state,
                             .has_aot = rec.has_aot,
                             .has_icon = rec.has_icon};
    snprintf(info.id, sizeof(info.id), "%s", rec.id);
    snprintf(info.name, sizeof(info.name), "%s", rec.name);
    snprintf(info.app_version, sizeof(info.app_version), "%s", rec.version);
    snprintf(info.category, sizeof(info.category), "%s", rec.category);
    memcpy(dst, &info, n);
    return 0;
}

static int32_t uninstall(wasm_exec_env_t env, uint32_t off, uint32_t len)
{
    if (!aster_idf_has_permission(ASTER_PERM_APPMGR))
        return ASTER_EPERM;
    if (launch_state.pending || LAUNCH_BUSY(env))
        return ASTER_EBUSY;
    char id[64];
    int r = launch_id(env, off, len, id);
    if (r)
        return r;
    if (!strcmp(id, aster_idf_app_identity()))
        return ASTER_EINVAL;
    return aster_app_mgr_uninstall(id);
}

bool aster_idf_take_handoff(aster_launch_transfer_t *out)
{
    bool pending = launch_state.pending;
    if (pending)
        *out = launch_state.transfer;
    memset(&launch_state, 0, sizeof(launch_state));
    return pending;
}

void aster_idf_begin_launch(const aster_launch_transfer_t *request)
{
    memset(&launch_state, 0, sizeof(launch_state));
    if (request) {
        launch_state.transfer = *request;
        launch_state.installed = true;
    }
    install_queued = false;
}

/* VM task only. Invalidate pending output, unread input and IME replies
 * even when the same permission is granted again before the next callback. */
bool aster_idf_apps_revoke(uint32_t revoked)
{
    if (revoked & aster_launch_permissions(launch_state.transfer.message.kind)) {
        launch_state.pending = launch_state.consumed = false;
        memset(&launch_state.transfer, 0, sizeof(launch_state.transfer));
    }
    return install_queued && (revoked & (ASTER_PERM_APPMGR | ASTER_PERM_FS | ASTER_PERM_KV));
}

static int32_t install(wasm_exec_env_t env, uint32_t p, uint32_t pn, uint32_t a, uint32_t an)
{
    if (!aster_idf_has_permission(ASTER_PERM_APPMGR) || !aster_idf_has_permission(ASTER_PERM_FS) ||
        !aster_idf_has_permission(ASTER_PERM_KV))
        return ASTER_EPERM;
    if (launch_state.pending || LAUNCH_BUSY(env))
        return ASTER_EBUSY;
    const char *package = svc_span(env, p, pn), *assets = svc_span(env, a, an);
    if (!package || !assets || pn < 7 || an < 7 || pn >= 160 || an >= 160 ||
        memchr(package, 0, pn) || memchr(assets, 0, an) || memcmp(package, "/data/", 6) ||
        memcmp(assets, "/data/", 6))
        return ASTER_EINVAL;
    char real_package[256], real_assets[256];
    int r = aster_idf_resolve_path(env, p, pn, false, real_package);
    if (r)
        return r;
    r = aster_idf_resolve_path(env, a, an, false, real_assets);
    if (r)
        return r;
    r = aster_app_mgr_queue_install(aster_idf_app_identity(), real_package, real_assets);
    if (!r) {
        install_queued = true;
        aster_idf_exit_current(0);
    }
    return r;
}


int32_t aster_idf_svc_apps(SVC_PARAMS)
{
    switch (route) {
    SVC_CASE(0, aster_appmgr_count, count);
    SVC_CASE(3, aster_appmgr_list, list);
    LAUNCH_CASES();
    SVC_CASE(2, aster_appmgr_uninstall, uninstall);
    SVC_CASE(4, aster_appmgr_install, install);
    default: return ASTER_ENOTSUP;
    }
}
