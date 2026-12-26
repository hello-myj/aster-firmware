/* SPDX-License-Identifier: MIT. Two concurrent UDP owners, no remote traffic. */
#define ASTER_NET_HOST_TEST
#define CONFIG_ASTER_NET 1
#include "aster_net.c"
#include "aster_net_event.c"
#define zsock_inet_ntop inet_ntop
#define aster_idf_network_cleanup network_release
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "network.c"

static uint64_t old_owner;
static int app_socket, cli_socket;

void network_before(wasm_exec_env_t env)
{
    aster_net_open_hdr_t hdr = {.size = sizeof(hdr), .version = 1, .proto = ASTER_NET_PROTO_UDP};
    memcpy(wasm_runtime_addr_app_to_native(wasm_runtime_get_module_inst(env), 300), &hdr, sizeof(hdr));
    app_socket = n_net_open(env, 300, sizeof(hdr));
    old_owner = context.network_owner;
    cli_socket = aster_net_open(ASTER_NET_CLI_OWNER, ASTER_NET_UDP, NULL, 0, 1000);
    assert(app_socket > 0 && cli_socket > 0 && old_owner != ASTER_NET_CLI_OWNER);
    service_tick();
    assert(!n_net_status(env, app_socket, 500, 72));
}

void network_after(wasm_exec_env_t env)
{
    uint32_t h, kind, state;
    struct aster_net_snapshot other;
    assert(!context.network_owner && !aster_net_event_take(old_owner, &h, &kind, &state));
    service_tick();
    assert(!aster_net_snapshot(ASTER_NET_CLI_OWNER, cli_socket, &other));
    int replacement = n_net_open(env, 300, sizeof(aster_net_open_hdr_t));
    assert(replacement > 0 && replacement != app_socket && context.network_owner != old_owner);
    assert(n_net_status(env, app_socket, 500, 72) == ASTER_EBADF);
    assert(!aster_net_close(ASTER_NET_CLI_OWNER, cli_socket));
    network_release();
    service_tick();
    assert(!psram_live);
}
