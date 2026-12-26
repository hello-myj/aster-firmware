/* SPDX-License-Identifier: MIT. Network service handles and reduced configurations. */
#ifndef ASTER_TEST_NO_NET
#define ASTER_NET_HOST_TEST
#include "../systems/zephyr/services/aster_net.c"
#include "../systems/zephyr/services/aster_net_event.c"
#endif
#include "net_bridge_host.h"

int main(void)
{
    guest a = {0};
#ifdef ASTER_TEST_NO_NET
    check_inaccessible(&a, ASTER_ENOTSUP);
    a.ctx.permissions = ASTER_PERM_NET;
    check_inaccessible(&a, ASTER_ENOTSUP);
    aster_native_release_network(&a.ctx);
    assert(!aster_net_public_handle(1, 1, 1));
#else
    grant_network(&a);
    guest b = {.ctx.permissions = ASTER_PERM_NET};
    aster_net_open_hdr_t req = {.size = sizeof(req), .version = ASTER_NET_ABI_VERSION};
    assert(guest_open(&a, &req, sizeof(req) - 1) == ASTER_EINVAL);
    req.proto = 9;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_ENOTSUP);
    req.proto = ASTER_NET_PROTO_WS;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_ENOTSUP);
    req.proto = ASTER_NET_PROTO_UDP;
    req.version++;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.version--;
    req.reserved1 = 1;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.reserved1 = 0;
    int h = guest_open(&a, &req, sizeof(req));
    assert(h > 0);
    service_tick();
    int other = guest_open(&b, &req, sizeof(req));
    assert(other > 0 && other != h);
    service_tick();
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_ENOSPC);
    assert(n_net_close(&a, other) == ASTER_EBADF);
    assert(n_net_status(&a, h, 500, 71) == ASTER_EINVAL);
    struct {
        aster_net_status_hdr_t hdr;
        aster_net_tcp_status_t tcp;
    } st;
    guest_status(&b, other, ASTER_NET_PROTO_UDP, &st, sizeof(st));
    assert(st.hdr.state_class == ASTER_NET_CLASS_READY);
    aster_net_io_t io = {.size = sizeof(io), .version = ASTER_NET_ABI_VERSION};
    assert(guest_io(&a, h, 99, &io) == ASTER_ENOTSUP);
    io.version++;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    io.version--;
    io.size--;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    a.ctx.permissions = 0;
    assert(n_net_cancel(&a, h) == ASTER_EPERM);
    assert(n_net_close(&a, h) == ASTER_EPERM);
    a.ctx.permissions = ASTER_PERM_NET;
    assert(!n_net_cancel(&a, h));
    guest_status(&a, h, ASTER_NET_PROTO_UDP, &st, sizeof(st));
    assert(st.hdr.state_class == ASTER_NET_CLASS_TERMINAL);
    assert(st.hdr.proto_state == ASTER_NETWORK_CANCELLED);
    assert(!n_net_close(&a, h));
    assert(n_net_close(&a, h) == ASTER_EBADF);
    assert(!n_net_close(&b, other));
    aster_native_release_network(&a.ctx);
    aster_native_release_network(&b.ctx);
    service_tick();
    assert(!psram_live);
    free(worker_stack);
#endif
    return 0;
}
