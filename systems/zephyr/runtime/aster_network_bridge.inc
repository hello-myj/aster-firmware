/* SPDX-License-Identifier: MIT
 * Included after native bridge memory/permission helpers. All callbacks run
 * on the APP worker. Background networking receives only numeric owner IDs
 * and copied host/payload bytes; never ctx, env or guest pointers.
 */
#if IS_ENABLED(CONFIG_ASTER_NET)
#include <aster/net.h>
#include "aster_net.h"
#include "aster_net_event.h"
#if defined(CONFIG_ASTER_MQTT)
#include "aster_mqtt.h"
#endif
#if defined(CONFIG_ASTER_WEBSOCKET)
#include "aster_ws.h"
#endif
#if defined(CONFIG_ASTER_HTTP)
#include "aster_http.h"
#endif
#include <errno.h>
#ifndef ASTER_NET_HOST_TEST
#include <zephyr/net/socket.h>
#endif
/* State numbers are part of the public ABI. Reject an accidental internal
 * reorder at compile time instead of silently returning different states. */
_Static_assert(ASTER_NET_TCP == ASTER_NETWORK_TCP && ASTER_NET_UDP == ASTER_NETWORK_UDP &&
                   ASTER_NET_OPENING == ASTER_NETWORK_OPENING &&
                   ASTER_NET_RESOLVING == ASTER_NETWORK_RESOLVING &&
                   ASTER_NET_CONNECTING == ASTER_NETWORK_CONNECTING &&
                   ASTER_NET_READY == ASTER_NETWORK_READY && ASTER_NET_EOF == ASTER_NETWORK_EOF &&
                   ASTER_NET_FAILED == ASTER_NETWORK_FAILED &&
                   ASTER_NET_CANCELLED == ASTER_NETWORK_CANCELLED,
               "network state ABI");
static uint64_t network_session = ASTER_NET_CLI_OWNER;

static int32_t network_error(int rc)
{
    if (rc >= 0)
        return rc;
    switch (-rc) {
    case EINVAL:
        return ASTER_EINVAL;
    case ENOMEM:
        return ASTER_ENOMEM;
    case EAGAIN:
        return ASTER_EAGAIN;
    case EBUSY:
        return ASTER_EBUSY;
    case EBADF:
        return ASTER_EBADF;
    case ENOSPC:
        return ASTER_ENOSPC;
    case ETIMEDOUT:
        return ASTER_ETIMEDOUT;
    case ECANCELED:
        return ASTER_ECANCELLED;
    case EMSGSIZE:
        return ASTER_EMSGSIZE;
    case EDESTADDRREQ:
        return ASTER_EDNS;
    case EPIPE:
        return ASTER_EPIPE;
    case ECONNRESET:
    case ENOTCONN:
        return ASTER_ECONNRESET;
    case ECONNREFUSED:
        return ASTER_ECONNREFUSED;
    case EHOSTUNREACH:
    case ENETUNREACH:
    case ENETDOWN:
        return ASTER_ENETUNREACH;
    case EAFNOSUPPORT:
    case ENOTSUP:
        return ASTER_ENOTSUP;
    default:
        return ASTER_EIO;
    }
}

static int32_t network_gate(wasm_exec_env_t env, uint64_t *owner)
{
    aster_app_ctx_t *ctx = ctx_of(env);
    if (!aster_ctx_perm(ctx, ASTER_PERM_NET))
        return ASTER_EPERM;
    if (!ctx->network_owner) {
        if (network_session == INT64_MAX)
            return ASTER_ENOSPC;
        ctx->network_owner = ++network_session;
    }
    *owner = ctx->network_owner;
    return ASTER_OK;
}

/* Bounds without setting a WAMR exception: malformed ABI inputs return
 * EINVAL and leave the guest alive. No arithmetic in the 32-bit domain. */
static uint8_t *network_buf(wasm_exec_env_t env, uint32_t off, uint32_t len)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    uint64_t end = 0;
    if (!inst || !off || !len || !wasm_runtime_get_app_addr_range(inst, off, NULL, &end) ||
        (uint64_t)off + len > end)
        return NULL;
    return wasm_runtime_addr_app_to_native(inst, off);
}

/* Exact, bounded host strings: no implicit terminator or embedded NUL. */
static bool network_host(wasm_exec_env_t env, uint32_t off, uint32_t len, char *host)
{
    if (!len || len > ASTER_NETWORK_HOST_MAX)
        return false;
    uint8_t *p = network_buf(env, off, len);
    if (!p)
        return false;
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t c = p[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '.'))
            return false;
    }
    memcpy(host, p, len);
    host[len] = 0;
    return true;
}

static int32_t n_net_info(wasm_exec_env_t env, uint32_t off, uint32_t size)
{
    uint64_t owner;
    int32_t rc = network_gate(env, &owner);
    if (rc)
        return rc;
    if (size < sizeof(aster_net_info_t))
        return ASTER_EINVAL;
    uint8_t *p = network_buf(env, off, sizeof(aster_net_info_t));
    if (!p)
        return ASTER_EINVAL;
    struct aster_net_interface_info fields;
    rc = aster_net_interface_info(&fields);
    if (rc)
        return network_error(rc);
    aster_net_info_t out = {.size = sizeof(out),
                                .version = ASTER_NET_ABI_VERSION,
                                .flags = fields.flags,
                                .max_connections = ASTER_NET_SLOTS,
                                .tcp_buffer_bytes = ASTER_NET_TCP_BUFFER,
                                .udp_payload_max = ASTER_NET_UDP_MAX,
                                .udp_queue_depth = ASTER_NET_UDP_DEPTH};
    if (fields.flags & ASTER_NETWORK_IF_IPV4)
        zsock_inet_ntop(AF_INET, &fields.ipv4, out.ipv4, sizeof(out.ipv4));
    memcpy(p, &out, sizeof(out));
    return ASTER_OK;
}

static int32_t net_socket_open(wasm_exec_env_t env, uint64_t owner, const aster_net_open_hdr_t *hdr)
{
    if (hdr->flags)
        return ASTER_EINVAL;
    if (hdr->proto == ASTER_NET_PROTO_UDP) {
        if (hdr->target.offset || hdr->target.length || hdr->port || hdr->timeout_ms)
            return ASTER_EINVAL;
        return network_error(aster_net_open(owner, ASTER_NET_UDP, NULL, 0, 5000));
    }
    char host[ASTER_NETWORK_HOST_MAX + 1];
    if (!hdr->port || hdr->port > 65535 || !hdr->timeout_ms || hdr->timeout_ms > 30000 ||
        !network_host(env, hdr->target.offset, hdr->target.length, host))
        return ASTER_EINVAL;
    return network_error(aster_net_open(owner, ASTER_NET_TCP, host, hdr->port, hdr->timeout_ms));
}

static int32_t net_socket_send(wasm_exec_env_t env, uint64_t owner, uint32_t h,
                               const aster_net_io_t *io)
{
    uint32_t len = io->data.length;
    if (len > ASTER_NETWORK_IO_MAX)
        return ASTER_EMSGSIZE;
    uint8_t *data = len ? network_buf(env, io->data.offset, len) : NULL;
    if (len && !data)
        return ASTER_EINVAL;
    struct aster_net_snapshot s;
    int rc = aster_net_snapshot(owner, h, &s);
    if (rc)
        return network_error(rc);
    char host[ASTER_NETWORK_HOST_MAX + 1];
    if (s.kind == ASTER_NET_UDP) {
        if (len > ASTER_NETWORK_UDP_MAX)
            return ASTER_EMSGSIZE;
        if (!io->port || io->port > 65535 ||
            !network_host(env, io->name.offset, io->name.length, host))
            return ASTER_EINVAL;
    } else if (io->name.offset || io->name.length || io->port)
        return ASTER_EINVAL;
    return network_error(
        aster_net_send(owner, h, data, len, s.kind == ASTER_NET_UDP ? host : NULL, io->port));
}

#define NET_PUB_SLOTS 16

struct net_pub {
    uint64_t owner;
    uint32_t handle, proto, internal;
    int used;
};
static struct net_pub net_pubs[NET_PUB_SLOTS];
static uint32_t net_pub_gen = 1;

static void net_pub_drop(uint64_t owner)
{
    for (int i = 0; i < NET_PUB_SLOTS; ++i)
        if (net_pubs[i].used && net_pubs[i].owner == owner)
            net_pubs[i].used = 0;
}

static int net_pub_count(uint64_t owner)
{
    int n = 0;
    for (int i = 0; i < NET_PUB_SLOTS; ++i)
        if (net_pubs[i].used && net_pubs[i].owner == owner)
            ++n;
    return n;
}

static int32_t net_pub_add(uint64_t owner, uint32_t proto, int32_t internal)
{
    if (net_pub_count(owner) >= 4)
        return ASTER_ENOSPC;
    for (int i = 0; i < NET_PUB_SLOTS; ++i)
        if (!net_pubs[i].used) {
            uint32_t h = (net_pub_gen << 8) | (uint32_t)(i + 1);
            if (++net_pub_gen > 0x00fffffeu)
                net_pub_gen = 1;
            net_pubs[i].owner = owner;
            net_pubs[i].handle = h;
            net_pubs[i].proto = proto;
            net_pubs[i].internal = (uint32_t)internal;
            net_pubs[i].used = 1;
            return (int32_t)h;
        }
    return ASTER_ENOSPC;
}

/* Every operation on a published handle checks the current permission and
 * session before accessing guest memory or touching a protocol service. */
static int32_t net_resolve(wasm_exec_env_t env, uint32_t handle, struct net_pub **out)
{
    uint64_t owner;
    int32_t rc = network_gate(env, &owner);
    if (rc)
        return rc;
    for (int i = 0; i < NET_PUB_SLOTS; ++i) {
        struct net_pub *p = &net_pubs[i];
        if (p->used && p->handle == handle && p->owner == owner) {
            *out = p;
            return ASTER_OK;
        }
    }
    return ASTER_EBADF;
}

uint32_t aster_net_public_handle(uint64_t owner, uint32_t kind, uint32_t internal)
{
    for (int i = 0; i < NET_PUB_SLOTS; ++i)
        if (net_pubs[i].used && net_pubs[i].owner == owner && net_pubs[i].proto == kind &&
            net_pubs[i].internal == internal)
            return net_pubs[i].handle;
    return 0;
}

void aster_native_release_network(aster_app_ctx_t *ctx)
{
    if (!ctx || !ctx->network_owner)
        return;
    net_pub_drop(ctx->network_owner);
    /* Wait only for the bounded service critical section, never DNS/socket
     * progress. Accept owner-close before retiring the session. Numeric IDs
     * remain unique while old DNS callbacks finish worker-owned cleanup. */
#if defined(CONFIG_ASTER_WEBSOCKET)
    while (aster_ws_svc_close_owner(ctx->network_owner) == -EAGAIN)
        k_sleep(K_MSEC(1));
#endif
#if defined(CONFIG_ASTER_MQTT)
    while (aster_mqtt_svc_close_owner(ctx->network_owner) == -EAGAIN)
        k_sleep(K_MSEC(1));
#endif
#if defined(CONFIG_ASTER_HTTP)
    while (aster_http_svc_close_owner(ctx->network_owner) == -EAGAIN)
        k_sleep(K_MSEC(1));
#endif
    while (aster_net_close_owner(ctx->network_owner) == -EAGAIN)
        k_sleep(K_MSEC(1));
    /* N5.5: pending state events must not outlive the session. */
    aster_net_event_drop_owner(ctx->network_owner);
    ctx->network_owner = 0;
}
#else
void aster_native_release_network(aster_app_ctx_t *ctx)
{
    (void)ctx;
}

uint32_t aster_net_public_handle(uint64_t o, uint32_t k, uint32_t i)
{
    (void)o;
    (void)k;
    (void)i;
    return 0;
}
#endif
