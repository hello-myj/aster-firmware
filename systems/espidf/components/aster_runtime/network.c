#include "aster_network.h"
/* SPDX-License-Identifier: MIT */
#include <zephyr/kernel.h>
#include <aster/aster.h>
#include <wasm_export.h>
#include "files.h"
#include "aster_perms.h"
#include <string.h>
#include <limits.h>

/* Reuse the network service bridge, including protocol ownership,
 * bounded payload copies, status/error mapping and stale-handle protection. */
typedef struct {
    uint64_t network_owner;
} aster_app_ctx_t;

static aster_app_ctx_t context;

#if IS_ENABLED(CONFIG_ASTER_NET)
static aster_app_ctx_t *ctx_of(wasm_exec_env_t env)
{
    (void)env;
    return &context;
}

static bool aster_ctx_perm(aster_app_ctx_t *ctx, uint32_t bit)
{
    (void)ctx;
    return aster_idf_has_permission(bit);
}
#endif

#include "../../../zephyr/runtime/aster_network_bridge.inc"
#include "../../../zephyr/runtime/aster_http_bridge.inc"
#include "../../../zephyr/runtime/aster_mqtt_bridge.inc"
#include "../../../zephyr/runtime/aster_ws_bridge.inc"
#include "../../../zephyr/runtime/aster_net_bridge.inc"

void aster_idf_network_cleanup(void)
{
    aster_native_release_network(&context);
}

bool aster_idf_network_event(aster_event_t *out)
{
    uint32_t handle, kind, state;
    if (!aster_network_event_take(context.network_owner, &handle, &kind, &state))
        return false;
    uint32_t public_handle = aster_net_public_handle(context.network_owner, kind, handle);
    if (!public_handle)
        return false;
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out);
    out->version = 1;
    out->type = ASTER_EVENT_SYS;
    out->timestamp_ms = k_uptime_get();
    out->u.sys.code = ASTER_SYS_NET_STATE;
    out->u.sys.value = public_handle;
    out->u.data[2] = kind;
    out->u.data[3] = state;
    return true;
}

#include "services.h"

int32_t aster_idf_svc_network(SVC_PARAMS)
{
    switch (route) {
    SVC_CASE(2, aster_net_info, n_net_info);
    SVC_CASE(2, aster_net_open, n_net_open);
    SVC_CASE(3, aster_net_status, n_net_status);
    SVC_CASE(4, aster_net_io, n_net_io);
    SVC_CASE(1, aster_net_cancel, n_net_cancel);
    SVC_CASE(1, aster_net_close, n_net_close);
    default: return ASTER_ENOTSUP;
    }
}
