/* SPDX-License-Identifier: MIT. Service 11 over an 8 KiB mock WASM address space. */
#pragma once
#include <assert.h>
#include <string.h>
#include <aster/aster.h>
#include "../systems/zephyr/services/aster_perms.h"
#define IS_ENABLED(n) (n)
#ifndef ASTER_TEST_NO_NET
#define CONFIG_ASTER_NET 1
#define zsock_inet_ntop inet_ntop
static unsigned slept;

static void k_sleep(int n)
{
    slept += n;
    net_lock = 0;
}

#endif

typedef struct aster_app_ctx {
    uint64_t network_owner;
    uint32_t permissions;
} aster_app_ctx_t;

typedef struct {
    aster_app_ctx_t ctx;
    uint8_t memory[8192];
} guest;

typedef guest *wasm_exec_env_t;
typedef guest *wasm_module_inst_t;

#ifdef CONFIG_ASTER_NET
static aster_app_ctx_t *ctx_of(guest *g)
{
    return &g->ctx;
}

static bool aster_ctx_perm(aster_app_ctx_t *ctx, uint32_t bit)
{
    return !!(ctx->permissions & bit);
}

static guest *wasm_runtime_get_module_inst(guest *g)
{
    return g;
}

static bool wasm_runtime_get_app_addr_range(guest *g, uint32_t off, void *start, uint64_t *end)
{
    (void)start;
    *end = sizeof(g->memory);
    return off < sizeof(g->memory);
}

static void *wasm_runtime_addr_app_to_native(guest *g, uint32_t off)
{
    return g->memory + off;
}

#endif
#include "../systems/zephyr/runtime/aster_network_bridge.inc"
#include "../systems/zephyr/runtime/aster_http_bridge.inc"
#include "../systems/zephyr/runtime/aster_mqtt_bridge.inc"
#include "../systems/zephyr/runtime/aster_ws_bridge.inc"
#include "../systems/zephyr/runtime/aster_net_bridge.inc"

/* Offset 0 is invalid. Permissions must be checked before any guest access. */
static void check_inaccessible(guest *g, int32_t expected)
{
    assert(n_net_info(g, 0, 0) == expected);
    assert(n_net_open(g, 0, 0) == expected);
    assert(n_net_status(g, 0, 0, 0) == expected);
    assert(n_net_io(g, 0, ASTER_NET_OP_RECV, 0, 0) == expected);
    assert(n_net_cancel(g, 0) == expected);
    assert(n_net_close(g, 0) == expected);
    assert(!g->ctx.network_owner);
}

#ifdef CONFIG_ASTER_NET
static void grant_network(guest *g)
{
    check_inaccessible(g, ASTER_EPERM);
    g->ctx.permissions = ASTER_PERM_WIFI;
    check_inaccessible(g, ASTER_EPERM);
    g->ctx.permissions = ASTER_PERM_NET;
}

/* Deliberately unaligned service buffers. */
enum { OPEN_OFF = 11, STATUS_OFF = 501, IO_OFF = 701 };

static int32_t guest_open(guest *g, const void *request, size_t bytes)
{
    assert(bytes <= sizeof(g->memory) - OPEN_OFF);
    memcpy(g->memory + OPEN_OFF, request, bytes);
    return n_net_open(g, OPEN_OFF, bytes);
}

static int32_t guest_io(guest *g, uint32_t h, uint32_t op, aster_net_io_t *io)
{
    memcpy(g->memory + IO_OFF, io, sizeof(*io));
    int32_t rc = n_net_io(g, h, op, IO_OFF, sizeof(*io));
    memcpy(io, g->memory + IO_OFF, sizeof(*io));
    return rc;
}

static void guest_status(guest *g, uint32_t h, uint32_t proto, void *out, size_t bytes)
{
    assert(bytes < sizeof(g->memory) - STATUS_OFF);
    g->memory[STATUS_OFF + bytes] = 0xA5;
    assert(!n_net_status(g, h, STATUS_OFF, bytes + 1));
    memcpy(out, g->memory + STATUS_OFF, bytes);
    const aster_net_status_hdr_t *hdr = out;
    assert(hdr->size == bytes && hdr->version == ASTER_NET_ABI_VERSION);
    assert(hdr->proto == proto && !hdr->reserved && g->memory[STATUS_OFF + bytes] == 0xA5);
}
#endif
