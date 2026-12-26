/* SPDX-License-Identifier: MIT. Actual native WS bridge over the real service
 * and POSIX loopback: guest address/length validation, copy-before-return,
 * stable error domain, ownership, quota refusal and APP-exit cleanup. */
#define main ws_service_regression_main
#include "ws_service_host.c"
#undef main
#define CONFIG_ASTER_HTTP 1
#include "net_bridge_host.h"

struct ws_request {
    aster_net_open_hdr_t hdr;
    aster_net_ws_open_t ws;
};

static const char auth[] = "Authorization: Bearer local-fixture\r\nDevice-Id: device\r\n";

static int bridge_open(guest *g)
{
    struct ws_request req = {.hdr = {.version = ASTER_NET_ABI_VERSION,
                                     .proto = ASTER_NET_PROTO_WS, .timeout_ms = 10000}};
#ifdef ASTER_WS_TLS_TEST
    const char *scheme = "wss";
    req.hdr.size = sizeof(req);
    req.hdr.flags = ASTER_NET_WS_HEADERS;
    req.ws.headers = (aster_string_t){300, sizeof(auth) - 1};
    memcpy(g->memory + 300, auth, sizeof(auth) - 1);
#else
    const char *scheme = "ws";
    req.hdr.size = sizeof(req.hdr);
#endif
    int n = snprintf((char *)g->memory + 200, 64, "%s://127.0.0.1:%u/echo", scheme, (unsigned)port);
    req.hdr.target = (aster_string_t){200, n};
    int h = guest_open(g, &req, req.hdr.size);
    assert(h > 0);
    /* The worker must have copied the URL and handshake headers before returning. */
    memset(g->memory + 200, 0, 200);
    return h;
}

static void check_open_arguments(guest *g)
{
    struct ws_request req = {.hdr = {.size = sizeof(req.hdr), .version = ASTER_NET_ABI_VERSION,
                                     .proto = ASTER_NET_PROTO_WS, .timeout_ms = 10000,
                                     .target = {200, 0}}};
    memcpy(g->memory + 200, "ws://1/1", 8);
    assert(guest_open(g, &req, sizeof(req.hdr)) == ASTER_EINVAL);
    req.hdr.target = (aster_string_t){8190, 9};
    assert(guest_open(g, &req, sizeof(req.hdr)) == ASTER_EINVAL);
    req.hdr.target = (aster_string_t){200, ASTER_WS_URL_LIMIT + 1};
    assert(guest_open(g, &req, sizeof(req.hdr)) == ASTER_EINVAL);
    req.hdr.target.length = 8;
    g->memory[204] = 0;
    assert(guest_open(g, &req, sizeof(req.hdr)) == ASTER_EINVAL);
    g->memory[204] = '/';
    req.hdr.timeout_ms = 50;
    assert(guest_open(g, &req, sizeof(req.hdr)) == ASTER_EINVAL);
    req.hdr.timeout_ms = 30001;
    assert(guest_open(g, &req, sizeof(req.hdr)) == ASTER_EINVAL);
    req.hdr.timeout_ms = 10000;
    req.hdr.flags = 2;
    assert(guest_open(g, &req, sizeof(req.hdr)) == ASTER_EINVAL);

    /* Headers require both the flag and the exact tail, and never go over cleartext. */
    req.hdr.flags = ASTER_NET_WS_HEADERS;
    assert(guest_open(g, &req, sizeof(req.hdr)) == ASTER_EINVAL);
    req.hdr.size = sizeof(req);
    assert(guest_open(g, &req, sizeof(req)) == ASTER_EINVAL);
    req.ws.headers = (aster_string_t){300, sizeof(auth) - 1};
    memcpy(g->memory + 300, auth, sizeof(auth) - 1);
    assert(guest_open(g, &req, sizeof(req)) == ASTER_EINVAL);
    memcpy(g->memory + 200, "wss://127.0.0.1/", 16);
    req.hdr.target.length = 16;
    req.hdr.flags = 0;
    assert(guest_open(g, &req, sizeof(req)) == ASTER_EINVAL);
    req.hdr.flags = ASTER_NET_WS_HEADERS;
    req.ws.headers.offset = 8190;
    assert(guest_open(g, &req, sizeof(req)) == ASTER_EINVAL);
    req.ws.headers = (aster_string_t){300, ASTER_WS_HEADERS_LIMIT + 1};
    assert(guest_open(g, &req, sizeof(req)) == ASTER_EINVAL);
#ifdef ASTER_WS_TLS_TEST
    memcpy(g->memory + 300, "Host: x\r\n", 9);
    req.ws.headers.length = 9;
    assert(guest_open(g, &req, sizeof(req)) == ASTER_EINVAL);
#else
    req.ws.headers.length = sizeof(auth) - 1;
    assert(guest_open(g, &req, sizeof(req)) == ASTER_ENOTSUP);
#endif
    assert(!ws_client && !psram_live);
}

static void settle(void)
{
    for (unsigned i = 0; i < 4000 && ws_client; i++)
        pump();
    if (ws_peer >= 0) {
        close(ws_peer);
        ws_peer = -1;
    }
    for (unsigned i = 0; i < 100; i++)
        pump();
    assert(!psram_live);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    server = socket(AF_INET, SOCK_STREAM, 0);
    assert(server >= 0);
    struct sockaddr_in a4 = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(!bind(server, (void *)&a4, sizeof(a4)));
    assert(!listen(server, 4));
    fcntl(server, F_SETFL, O_NONBLOCK);
    socklen_t len = sizeof(a4);
    assert(!getsockname(server, (void *)&a4, &len));
    port = ntohs(a4.sin_port);

    /* Private errno never leaks: certificates map ECERT, framing/UTF-8 to
     * EPROTO and a drained closed client reports stable EPIPE. */
    struct aster_ws_snapshot cert = {.tls_verify = 4};
    assert(ws_error(-EACCES, &cert) == ASTER_ECERT);
    assert(ws_error(-EACCES, NULL) == ASTER_EPERM);
    assert(ws_error(-EPROTO, NULL) == ASTER_EPROTO);
    assert(ws_error(-EILSEQ, NULL) == ASTER_EPROTO);
    assert(ws_error(-ENODATA, NULL) == ASTER_EPIPE);

    guest a = {0}, b = {.ctx.permissions = ASTER_PERM_NET};
    grant_network(&a);
    check_open_arguments(&a);
    int h = bridge_open(&a);
    upgrade();
    struct {
        aster_net_status_hdr_t hdr;
        aster_net_ws_status_t ws;
    } st;
    assert(n_net_status(&b, h, STATUS_OFF, sizeof(st)) == ASTER_EBADF);
    assert(n_net_status(&a, 0, STATUS_OFF, sizeof(st)) == ASTER_EBADF);
    assert(n_net_status(&a, h, 8190, sizeof(st)) == ASTER_EINVAL);
    assert(n_net_status(&a, h, STATUS_OFF, sizeof(st) - 1) == ASTER_EINVAL);
    guest_status(&a, h, ASTER_NET_PROTO_WS, &st, sizeof(st));
    assert(st.hdr.proto_state == ASTER_WS_STATE_READY && st.hdr.state_class == ASTER_NET_CLASS_READY);
    assert(!st.hdr.error && !st.hdr.rx_queued && !st.hdr.tx_queued && !st.ws.received && !st.ws.sent);
    assert(!st.ws.close_code && !st.hdr.certificate_flags && !st.ws.reserved);

    /* Send validation without touching the bounded slot. */
    aster_net_io_t tx = {.size = sizeof(tx), .version = ASTER_NET_ABI_VERSION};
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EINVAL);
    tx.flags = 3u << 8;
    tx.data = (aster_string_t){200, 1};
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EINVAL);
    tx.flags = ASTER_WS_OPCODE_BINARY << 8;
    tx.data.length = ASTER_WS_MESSAGE_LIMIT + 1;
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EMSGSIZE);
    tx.data.length = 0;
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EINVAL);
    tx.data = (aster_string_t){8190, 4};
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_EINVAL);

    /* One empty text message round-trips; length 0 is distinct from EAGAIN. */
    tx.flags = ASTER_WS_OPCODE_TEXT << 8;
    tx.data = (aster_string_t){0};
    assert(!guest_io(&a, h, ASTER_NET_OP_SEND, &tx));
    expect_client(1, NULL, 0);
    const uint8_t empty_text[] = {0x81, 0};
    wire(empty_text, sizeof(empty_text));
    uint8_t *payload = a.memory + 1001;
    memset(payload, 0xEE, 64);
    aster_net_io_t rx = {.size = sizeof(rx), .version = ASTER_NET_ABI_VERSION,
                         .data = {8190, ASTER_WS_MESSAGE_LIMIT}};
    assert(n_net_io(&a, h, ASTER_NET_OP_RECV, 8190, sizeof(rx)) == ASTER_EINVAL);
    assert(n_net_io(&a, h, ASTER_NET_OP_RECV, IO_OFF, sizeof(rx) - 1) == ASTER_EINVAL);
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_EINVAL);
    rx.data.offset = IO_OFF;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_EINVAL);
    rx.data.offset = 1001;
    assert(!guest_io(&a, h, ASTER_NET_OP_RECV, &rx));
    assert(rx.flags == (ASTER_WS_OPCODE_TEXT << 8) && !rx.required && payload[0] == 0xEE);
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_EAGAIN);

    /* Payload copies at call time: later guest edits must not leak in. */
    memcpy(a.memory + 200, "abc", 3);
    tx.data = (aster_string_t){200, 3};
    assert(!guest_io(&a, h, ASTER_NET_OP_SEND, &tx));
    memset(a.memory + 200, 0x5A, 3);
    expect_client(1, (const uint8_t *)"abc", 3);
    const uint8_t echo_text[] = {0x81, 3, 'a', 'b', 'c'};
    wire(echo_text, sizeof(echo_text));
    memset(payload, 0xEE, 64);
    rx.data.length = 2;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_EMSGSIZE);
    rx.data.length = ASTER_WS_MESSAGE_LIMIT;
    assert(!guest_io(&a, h, ASTER_NET_OP_RECV, &rx));
    assert(rx.required == 3 && !memcmp(payload, "abc", 3));
    assert(payload[3] == 0xEE && payload[63] == 0xEE);

    /* Server-pushed ordered messages keep boundaries; invalid recv preserves. */
    const uint8_t qa[] = {0x82, 1, 0x41}, qb[] = {0x82, 1, 0x42};
    wire(qa, sizeof(qa));
    wire(qb, sizeof(qb));
    steps(100);
    guest_status(&a, h, ASTER_NET_PROTO_WS, &st, sizeof(st));
    assert(st.hdr.rx_queued == 1 && st.ws.received == 3); /* qb held: one bounded slot */
    assert(!guest_io(&a, h, ASTER_NET_OP_RECV, &rx));
    assert(rx.required == 1 && payload[0] == 0x41 && (rx.flags >> 8) == ASTER_WS_OPCODE_BINARY);
    steps(100); /* worker assembles the queued second message */
    assert(!guest_io(&a, h, ASTER_NET_OP_RECV, &rx));
    assert(rx.required == 1 && payload[0] == 0x42);
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_EAGAIN);

    /* Protocol fault maps to one stable domain and remains on recv/status. */
    const uint8_t masked_from_peer[] = {0x81, 0x80, 0, 0, 0, 0};
    wire(masked_from_peer, sizeof(masked_from_peer));
    guest_status(&a, h, ASTER_NET_PROTO_WS, &st, sizeof(st));
    assert(st.hdr.proto_state == ASTER_WS_STATE_FAILED && st.hdr.error == ASTER_EPROTO);
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_EPROTO);
    assert(!n_net_close(&a, h));
    settle();

    /* Peer close: buffered input precedes the terminal drained state. */
    h = bridge_open(&a);
    upgrade();
    const uint8_t kept[] = {0x82, 1, 0x49};
    wire(kept, sizeof(kept));
    steps(50);
    const uint8_t bye[] = {0x88, 2, 3, 232};
    wire(bye, sizeof(bye));
    steps(50);
    assert(!guest_io(&a, h, ASTER_NET_OP_RECV, &rx));
    assert(rx.required == 1 && payload[0] == 0x49);
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_EPIPE);
    guest_status(&a, h, ASTER_NET_PROTO_WS, &st, sizeof(st));
    assert(st.hdr.proto_state == ASTER_WS_STATE_CLOSED && st.ws.close_code == 1000 && !st.hdr.error);
    assert(!n_net_close(&a, h));
    settle();

    /* cancel keeps the handle and a stable CANCELLED terminal until close;
     * a completed buffered message is delivered before the terminal error. */
    h = bridge_open(&a);
    upgrade();
    const uint8_t pre[] = {0x82, 1, 0x4F};
    wire(pre, sizeof(pre));
    steps(50);
    assert(!n_net_cancel(&a, h));
    steps(5);
    assert(!guest_io(&a, h, ASTER_NET_OP_RECV, &rx));
    assert(rx.required == 1 && payload[0] == 0x4F); /* completed first, then terminal */
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &rx) == ASTER_ECANCELLED);
    guest_status(&a, h, ASTER_NET_PROTO_WS, &st, sizeof(st));
    assert(st.hdr.proto_state == ASTER_WS_STATE_CANCELLED && st.hdr.error == ASTER_ECANCELLED);
    /* Post-terminal send is refused; not-cancelled-not-ready maps ECONNRESET,
     * matching HTTP/MQTT where only READY accepts a new message. */
    tx.flags = ASTER_WS_OPCODE_BINARY << 8;
    tx.data = (aster_string_t){0};
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &tx) == ASTER_ECONNRESET);
    assert(!n_net_close(&a, h));
    settle();

    /* Single-client quota: a second APP is refused without touching slots,
     * and recovery works after the holder closes. */
    int h2 = bridge_open(&b);
    upgrade();
    memcpy(a.memory + 200, "ws://127.0.0.1:9/echo", 21);
    aster_net_open_hdr_t req = {.size = sizeof(req), .version = ASTER_NET_ABI_VERSION,
                                .proto = ASTER_NET_PROTO_WS, .target = {200, 21}, .timeout_ms = 10000};
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_ENOSPC);
    assert(!n_net_close(&b, h2));
    settle();

    /* Stop/trap/init-failure cleanup path used by the runtime: WS closes
     * with the session owner; the next session gets a fresh owner so old
     * handles can never be addressed again. */
    h = bridge_open(&a);
    upgrade();
    uint64_t retired = a.ctx.network_owner;
    assert(ws_client && ws_client->owner == retired);
    aster_native_release_network(&a.ctx);
    assert(!a.ctx.network_owner); /* session retired on stop/trap */
    settle();
    /* A new call mints a fresh owner; the old handle stays permanently dead. */
    assert(n_net_status(&a, h, STATUS_OFF, sizeof(st)) == ASTER_EBADF);
    assert(a.ctx.network_owner && a.ctx.network_owner != retired);

    close(server);
    puts("WS bridge guest boundaries, copy, ownership and exit cleanup OK");
    return 0;
}
