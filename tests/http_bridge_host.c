/* SPDX-License-Identifier: MIT: actual service + actual native bridge. */
#define ASTER_NET_HOST_TEST
#include "../systems/zephyr/services/aster_net.c"
#include "../systems/zephyr/services/aster_net_event.c"
#define ASTER_HTTP_HOST_TEST
#include "../systems/zephyr/services/aster_http.c"
#define CONFIG_ASTER_HTTP 1
#include "net_bridge_host.h"

static void tick(void)
{
    ++host_now;
    service_tick();
    http_tick();
}

int main(void)
{
    guest a = {0}, b = {.ctx.permissions = ASTER_PERM_NET};
    grant_network(&a);
    int listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert(listener >= 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(!bind(listener, (void *)&addr, sizeof(addr)) && !listen(listener, 4));
    socklen_t len = sizeof(addr);
    assert(!getsockname(listener, (void *)&addr, &len));
    assert(!fcntl(listener, F_SETFL, O_NONBLOCK));
    snprintf((char *)a.memory + 100, 200, "http://127.0.0.1:%u/test", ntohs(addr.sin_port));
    uint32_t un = strlen((char *)a.memory + 100);
    struct {
        aster_net_open_hdr_t hdr;
        aster_net_http_open_t http;
    } req = {.hdr = {.size = sizeof(req), .version = ASTER_NET_ABI_VERSION,
                     .proto = ASTER_NET_PROTO_HTTP, .target = {UINT32_MAX, un}, .timeout_ms = 1000},
             .http = {.method = ASTER_HTTP_METHOD_GET, .body_limit = 100}};
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.hdr.target = (aster_string_t){100, UINT32_MAX};
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.hdr.target.length = un + 1;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.hdr.target.length = un;
    req.http.headers.offset = 300;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.http.headers.offset = 0;
    req.http.body.length = 1;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.http.body.length = 0;
    req.hdr.timeout_ms = 0;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.hdr.timeout_ms = 10000;
    int h = guest_open(&a, &req, sizeof(req));
    assert(h > 0);
    /* Request URL was copied: overwrite guest memory before worker starts. */
    memset(a.memory + 100, 'x', un);
    struct {
        aster_net_status_hdr_t hdr;
        aster_net_http_status_t http;
    } st;
    assert(n_net_status(&b, h, STATUS_OFF, sizeof(st)) == ASTER_EBADF);
    assert(n_net_close(&b, h) == ASTER_EBADF);
    assert(n_net_cancel(&b, h) == ASTER_EBADF);
    assert(n_net_status(&a, h, STATUS_OFF, sizeof(st) - 1) == ASTER_EINVAL);
    assert(n_net_status(&a, h, UINT32_MAX, sizeof(st)) == ASTER_EINVAL);
    aster_net_io_t io = {.size = sizeof(io), .version = ASTER_NET_ABI_VERSION};
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    io.data = (aster_string_t){8190, 8};
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    int remote = -1;
    char request[2048] = {0};
    for (unsigned i = 0; i < 10000 && !strstr(request, "\r\n\r\n"); ++i) {
        tick();
        if (remote < 0) {
            remote = accept(listener, NULL, NULL);
            if (remote >= 0)
                fcntl(remote, F_SETFL, O_NONBLOCK);
        }
        if (remote >= 0) {
            size_t n = strlen(request);
            int rc = recv(remote, request + n, sizeof(request) - n - 1, 0);
            if (rc > 0)
                request[n + rc] = 0;
        }
    }
    assert(strstr(request, "GET /test HTTP/1.1"));
    const char *wire =
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nX-Test: one\r\nX-Test: two\r\n\r\nhello";
    assert(send(remote, wire, strlen(wire), 0) == (int)strlen(wire));
    for (unsigned i = 0; i < 10000; ++i) {
        tick();
        guest_status(&a, h, ASTER_NET_PROTO_HTTP, &st, sizeof(st));
        if (st.hdr.proto_state == ASTER_HTTP_STATE_DONE)
            break;
    }
    assert(st.hdr.proto_state == ASTER_HTTP_STATE_DONE && st.http.http_status == 200);
    assert(st.hdr.state_class == ASTER_NET_CLASS_TERMINAL && !st.hdr.error);
    assert(st.http.received == 5 && st.http.content_length == 5 && st.hdr.rx_queued == 5 &&
           st.http.flags == (ASTER_HTTP_FLAG_HEADERS | ASTER_HTTP_FLAG_LENGTH));
    assert(!st.hdr.certificate_flags && !st.http.reserved);
    /* Invalid destinations must not consume the body. */
    io.data.length = 5;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    io.data.offset = IO_OFF - 1;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    strcpy((char *)a.memory + 100, "x-test");
    io.name = (aster_string_t){100, 6};
    io.aux = 1;
    io.data = (aster_string_t){600, 2};
    assert(guest_io(&a, h, ASTER_NET_OP_HEADER, &io) == ASTER_EMSGSIZE);
    assert(io.required == 3);
    io.data = (aster_string_t){IO_OFF + offsetof(aster_net_io_t, required) - 1, 4};
    assert(guest_io(&a, h, ASTER_NET_OP_HEADER, &io) == ASTER_EINVAL);
    assert(n_net_io(&a, h, ASTER_NET_OP_HEADER, 8190, sizeof(io)) == ASTER_EINVAL);
    io.data.offset = 600;
    assert(guest_io(&a, h, ASTER_NET_OP_HEADER, &io) == 3);
    assert(io.required == 3 && !memcmp(a.memory + 600, "two", 3));
    io.aux++;
    assert(guest_io(&a, h, ASTER_NET_OP_HEADER, &io) == ASTER_ENOENT);
    io.data = (aster_string_t){601, 5};
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == 5);
    assert(io.required == 5 && !memcmp(a.memory + 601, "hello", 5));
    assert(!guest_io(&a, h, ASTER_NET_OP_RECV, &io) && !io.required);
    struct aster_http_snapshot snap = {.tls_verify = 4, .tls_error = -1};
    assert(http_error(-EACCES, &snap) == ASTER_ECERT);
    assert(http_error(-EPROTO, &snap) == ASTER_EPROTO);
    assert(http_error(-ELOOP, &snap) == ASTER_EREDIRECT);
    assert(http_error(-ENODATA, &snap) == ASTER_ECLOCK);
    assert(http_error(-EIO, &snap) == ASTER_ETLS);
    snap.tls_verify = UINT32_MAX;
    assert(http_error(-EACCES, &snap) == ASTER_EPERM);
    snap.transport_error = -EPIPE;
    assert(http_error(-EIO, &snap) == ASTER_EIO);
    uint64_t old_owner = a.ctx.network_owner;
    aster_native_release_network(&a.ctx);
    assert(!a.ctx.network_owner && !slept);
    assert(n_net_status(&a, h, STATUS_OFF, sizeof(st)) == ASTER_EBADF);
    assert(a.ctx.network_owner != old_owner);
    tick();
    tick();
    struct aster_http_stats stats;
    assert(!aster_http_svc_get_stats(&stats) && !stats.active);
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EBADF);
    close(remote);
    close(listener);
    puts("HTTP bridge bounds, ownership, copied inputs and cleanup OK");
    return 0;
}
