/* SPDX-License-Identifier: MIT: actual service + actual native bridge. */
#define ASTER_NET_HOST_TEST
#include "../systems/zephyr/services/aster_net.c"
#include "../systems/zephyr/services/aster_net_event.c"
#include "net_bridge_host.h"

static void tick(void)
{
    host_now++;
    service_tick();
}

int main(void)
{
    guest a = {0}, b = {0};
    grant_network(&a);
    b.ctx.permissions = ASTER_PERM_NET;
    aster_net_open_hdr_t req = {.size = sizeof(req), .version = ASTER_NET_ABI_VERSION,
                                .proto = ASTER_NET_PROTO_TCP, .target = {100, UINT32_MAX},
                                .port = 80, .timeout_ms = 10};
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req = (aster_net_open_hdr_t){.size = sizeof(req), .version = ASTER_NET_ABI_VERSION,
                                 .proto = ASTER_NET_PROTO_UDP, .port = 1};
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.port = 0;
    assert(n_net_info(&a, 100, 43) == ASTER_EINVAL);
    assert(n_net_info(&a, UINT32_MAX, 44) == ASTER_EINVAL);
    assert(!n_net_info(&a, 100, 44));
    aster_net_info_t info;
    memcpy(&info, a.memory + 100, sizeof(info));
    assert(sizeof(info) == 44 && info.flags == 15 && info.max_connections == 2 &&
           info.udp_payload_max == 1200);
    assert(!strcmp(info.ipv4, "127.0.0.1") && !worker_stack);
    host_iface.lock = 1;
    assert(n_net_info(&a, 100, 44) == ASTER_EAGAIN);
    host_iface.lock = 0;
    host_if_missing = 1;
    assert(!n_net_info(&a, 100, 44));
    memcpy(&info, a.memory + 100, 44);
    assert(!info.flags && !info.ipv4[0]);
    host_if_missing = 0;
    host_if_no_address = 1;
    assert(!n_net_info(&a, 100, 44));
    memcpy(&info, a.memory + 100, 44);
    assert(info.flags == 7 && !info.ipv4[0]);
    host_if_no_address = 0;
    int h = guest_open(&a, &req, sizeof(req));
    assert(h > 0);
    tick();
    int other = guest_open(&b, &req, sizeof(req));
    assert(other > 0);
    tick();
    assert(a.ctx.network_owner != b.ctx.network_owner &&
           a.ctx.network_owner != ASTER_NET_CLI_OWNER);
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_ENOSPC);
    assert(n_net_close(&a, other) == ASTER_EBADF);
    uint32_t internal, kind, state;
    assert(aster_net_event_take(a.ctx.network_owner, &internal, &kind, &state));
    assert(kind == ASTER_NET_PROTO_UDP);
    assert(aster_net_public_handle(a.ctx.network_owner, kind, internal) == (uint32_t)h);
    assert(aster_net_close(ASTER_NET_CLI_OWNER, internal) == -EBADF);
    struct {
        aster_net_status_hdr_t hdr;
        aster_net_tcp_status_t tcp;
    } st;
    assert(n_net_status(&a, h, UINT32_MAX, sizeof(st)) == ASTER_EINVAL);
    assert(n_net_status(&a, h, 0, sizeof(st)) == ASTER_EINVAL);
    assert(n_net_status(&a, h, 100, sizeof(st) - 1) == ASTER_EINVAL);
    guest_status(&b, other, ASTER_NET_PROTO_UDP, &st, sizeof(st));
    assert(st.tcp.local_port && st.tcp.kind == ASTER_NET_UDP);
    strcpy((char *)a.memory + 100, "127.0.0.1");
    memcpy(a.memory + 200, "hello", 5);
    aster_net_io_t tx = {.size = sizeof(tx), .version = ASTER_NET_ABI_VERSION,
                         .name = {100, 9}, .data = {UINT32_MAX, 5}, .port = st.tcp.local_port};
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EINVAL);
    tx.data = (aster_string_t){200, UINT32_MAX};
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EMSGSIZE);
    tx.data.length = 1201;
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EMSGSIZE);
    tx.data.length = 5;
    tx.name.length = UINT32_MAX;
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EINVAL);
    tx.name.length = 9;
    tx.port = 65536;
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EINVAL);
    tx.port = st.tcp.local_port;
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == 5);
    memset(a.memory + 200, 0, 5);
    tick();
    tick();
    tick();
    aster_net_io_t rx = {.size = sizeof(rx), .version = ASTER_NET_ABI_VERSION,
                         .data = {IO_OFF, 5}};
    assert(n_net_io(&b, other, ASTER_NET_OP_RECV, 8190, sizeof(rx)) == ASTER_EINVAL);
    assert(n_net_io(&b, other, ASTER_NET_OP_RECV, IO_OFF, sizeof(rx) - 1) == ASTER_EINVAL);
    assert(guest_io(&b, other, ASTER_NET_OP_RECV, &rx) == ASTER_EINVAL);
    rx.data.offset = UINT32_MAX;
    assert(guest_io(&b, other, ASTER_NET_OP_RECV, &rx) == ASTER_EINVAL);
    rx.data = (aster_string_t){1001, UINT32_MAX};
    assert(guest_io(&b, other, ASTER_NET_OP_RECV, &rx) == ASTER_EINVAL);
    rx.data.length = 4;
    assert(guest_io(&b, other, ASTER_NET_OP_RECV, &rx) == ASTER_EMSGSIZE);
    assert(rx.required == 5);
    rx.data.length = rx.required;
    assert(guest_io(&b, other, ASTER_NET_OP_RECV, &rx) == 5);
    assert(rx.required == 5 && rx.port && !strcmp(rx.ipv4, "127.0.0.1"));
    assert(!memcmp(b.memory + rx.data.offset, "hello", 5));
    assert(guest_io(&b, other, ASTER_NET_OP_RECV, &rx) == ASTER_EAGAIN);
    tx.data = (aster_string_t){0};
    assert(!guest_io(&a, h, ASTER_NET_OP_SEND, &tx));
    tick();
    tick();
    tick();
    rx.data = (aster_string_t){0};
    assert(!guest_io(&b, other, ASTER_NET_OP_RECV, &rx));
    assert(!n_net_cancel(&a, h));
    tick();
    guest_status(&a, h, ASTER_NET_PROTO_UDP, &st, sizeof(st));
    assert(st.hdr.proto_state == ASTER_NETWORK_CANCELLED && st.hdr.error == ASTER_ECANCELLED);
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_ECANCELLED);
    uint64_t retired = a.ctx.network_owner;
    net_lock = 1;
    aster_native_release_network(&a.ctx);
    assert(slept == 1 && !a.ctx.network_owner);
    tick();
    assert(n_net_close(&a, h) == ASTER_EBADF && a.ctx.network_owner != retired);
    aster_native_release_network(&a.ctx);
    aster_native_release_network(&b.ctx);
    tick();
    assert(!psram_live);
    /* DNS status and returned IO errors share the stable category. */
    strcpy((char *)a.memory + 100, "missing.test");
    dns_mode = 2;
    req.proto = ASTER_NET_PROTO_TCP;
    req.target = (aster_string_t){100, 12};
    req.port = 80;
    req.timeout_ms = 100;
    h = guest_open(&a, &req, sizeof(req));
    assert(h > 0);
    tick();
    tick();
    guest_status(&a, h, ASTER_NET_PROTO_TCP, &st, sizeof(st));
    assert(st.hdr.error == ASTER_EDNS);
    rx.data = (aster_string_t){200, 10};
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_EDNS);
    rx.data.length = 1;
    rx.port = 0;
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &rx) == ASTER_EDNS);
    aster_native_release_network(&a.ctx);
    tick();
    assert(!psram_live);
    assert(network_error(-EPIPE) == ASTER_EPIPE && network_error(-ETIMEDOUT) == ASTER_ETIMEDOUT);
    assert(network_error(-ECONNREFUSED) == ASTER_ECONNREFUSED &&
           network_error(-ECONNRESET) == ASTER_ECONNRESET);
    free(worker_stack);
    return 0;
}
