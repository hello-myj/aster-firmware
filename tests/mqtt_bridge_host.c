/* SPDX-License-Identifier: MIT. Actual native bridge, worker and TCP wire. */
#define main mqtt_service_regression_main
#include "mqtt_service_host.c"
#undef main
#define CONFIG_ASTER_HTTP 1
#include "net_bridge_host.h"

static void broker_connect(guest *g, int h)
{
    struct {
        aster_net_status_hdr_t hdr;
        aster_net_mqtt_status_t mqtt;
    } st;
    broker_packet(1);
    wire("\x20", 1);
    guest_status(g, h, ASTER_NET_PROTO_MQTT, &st, sizeof(st));
    assert(st.hdr.proto_state == ASTER_MQTT_STATE_CONNACK);
    assert(st.hdr.state_class == ASTER_NET_CLASS_CONNECTING);
    wire("\x02\x00\x00", 3);
    guest_status(g, h, ASTER_NET_PROTO_MQTT, &st, sizeof(st));
    assert(st.hdr.proto_state == ASTER_MQTT_STATE_READY);
    assert(st.hdr.state_class == ASTER_NET_CLASS_READY && !st.hdr.error && !st.mqtt.connack);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    dns_mode = 1;
    struct aster_mqtt_snapshot rejected = {.tls_verify = 4};
    assert(mqtt_error(-EACCES, &rejected) == ASTER_ECERT);
    assert(mqtt_error(-EPROTO, NULL) == ASTER_EPROTO);
    guest a = {0}, b = {.ctx.permissions = ASTER_PERM_NET};
    grant_network(&a);
    broker = socket(AF_INET, SOCK_STREAM, 0);
    assert(broker >= 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(!bind(broker, (void *)&addr, sizeof(addr)) && !listen(broker, 4));
    socklen_t n = sizeof(addr);
    assert(!getsockname(broker, (void *)&addr, &n));
    fcntl(broker, F_SETFL, O_NONBLOCK);
    broker_port = ntohs(addr.sin_port);
    memcpy(a.memory + 200, "127.0.0.1", 9);
    memcpy(a.memory + 300, "bridge-test", 11);
    struct {
        aster_net_open_hdr_t hdr;
        aster_net_mqtt_open_t mqtt;
    } req = {.hdr = {.size = sizeof(req), .version = ASTER_NET_ABI_VERSION,
                     .proto = ASTER_NET_PROTO_MQTT, .target = {200, 9},
                     .port = broker_port, .timeout_ms = 10000},
             .mqtt = {.keepalive_s = 5, .client_id = {300, 11}}};
    assert(guest_open(&a, &req, sizeof(req) - 1) == ASTER_EINVAL);
    assert(n_net_open(&a, 8190, sizeof(req)) == ASTER_EINVAL);
    req.hdr.version++;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.hdr.version--;
    req.hdr.flags = 8;
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
#ifdef ASTER_MQTT_TLS_TEST
    req.hdr.flags = ASTER_MQTT_FLAG_TLS;
#else
    req.hdr.flags = 0;
#endif
    req.mqtt.password = (aster_string_t){8190, 20};
    assert(guest_open(&a, &req, sizeof(req)) == ASTER_EINVAL);
    req.mqtt.password = (aster_string_t){0};
    int h = guest_open(&a, &req, sizeof(req));
    assert(h > 0);
    /* Host/client/options lifetime independent of guest after connect. */
    memset(a.memory + OPEN_OFF, 0, 320);
    broker_connect(&a, h);
    assert(n_net_status(&b, h, STATUS_OFF, 72) == ASTER_EBADF);
    assert(n_net_cancel(&b, h) == ASTER_EBADF);
    assert(n_net_close(&b, h) == ASTER_EBADF);
    assert(n_net_status(&a, h, 8190, 72) == ASTER_EINVAL);
    memcpy(a.memory + 200, "a", 1);
    memcpy(a.memory + 300, "binary\0ok", 9);
    aster_net_io_t io = {.size = sizeof(io), .version = ASTER_NET_ABI_VERSION,
                         .name = {200, 1}, .data = {8190, 10}};
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &io) == ASTER_EINVAL);
    io.data = (aster_string_t){300, 1025};
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &io) == ASTER_EMSGSIZE);
    io.data = (aster_string_t){0};
    io.flags = 2;
    assert(guest_io(&a, h, ASTER_NET_OP_SEND, &io) == ASTER_EINVAL);
    io.data = (aster_string_t){300, 9};
    io.flags = 1;
    int op = guest_io(&a, h, ASTER_NET_OP_SEND, &io);
    assert(op > 0);
    memset(a.memory + 300, 'x', 9);
    io.aux = op;
    io.required = UINT32_MAX;
    assert(n_net_io(&a, h, ASTER_NET_OP_OPERATION, 8190, sizeof(io)) == ASTER_EINVAL);
    assert(guest_io(&a, h, ASTER_NET_OP_OPERATION, &io) == ASTER_EAGAIN);
    unsigned id = broker_packet(3);
    uint8_t ack[] = {0x40, 2, id >> 8, id & 255};
    wire(ack, 4);
    assert(!guest_io(&a, h, ASTER_NET_OP_OPERATION, &io));
    assert(!io.required);
    io.aux += 100;
    assert(guest_io(&a, h, ASTER_NET_OP_OPERATION, &io) == ASTER_ENOENT);
    io.flags = 2;
    assert(guest_io(&a, h, ASTER_NET_OP_SUBSCRIBE, &io) == ASTER_EINVAL);
    io.flags = 1;
    op = guest_io(&a, h, ASTER_NET_OP_SUBSCRIBE, &io);
    assert(op > 0);
    id = broker_packet(8);
    uint8_t suback[] = {0x90, 3, id >> 8, id & 255, 1};
    wire(suback, 5);
    op = guest_io(&a, h, ASTER_NET_OP_UNSUBSCRIBE, &io);
    assert(op > 0);
    id = broker_packet(10);
    uint8_t unsuback[] = {0xb0, 2, id >> 8, id & 255};
    wire(unsuback, 4);
    /* Invalid destination must not consume a queued empty/binary message. */
    wire("\x30\x06\x00\x01"
         "a\0xy",
         8);
    assert(n_net_io(&a, h, ASTER_NET_OP_RECV, 8190, sizeof(io)) == ASTER_EINVAL);
    assert(n_net_io(&a, h, ASTER_NET_OP_RECV, IO_OFF, sizeof(io) - 1) == ASTER_EINVAL);
    io.name = (aster_string_t){8190, ASTER_MQTT_TOPIC_LIMIT};
    io.data = (aster_string_t){1200, ASTER_MQTT_PAYLOAD_LIMIT};
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    io.name.offset = IO_OFF - 1;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    io.name.offset = 1001;
    io.data.offset = 8190;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    io.data.offset = IO_OFF;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    io.data.offset = 1002;
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EINVAL);
    io.data.offset = 1200;
    assert(!guest_io(&a, h, ASTER_NET_OP_RECV, &io));
    assert(io.port == 1 && a.memory[1001] == 'a' && !io.flags);
    assert(io.required == 3 && !memcmp(a.memory + 1200, "\0xy", 3) && !a.memory[1203]);
    assert(guest_io(&a, h, ASTER_NET_OP_RECV, &io) == ASTER_EAGAIN);
    assert(!n_net_cancel(&a, h));
    pump();
    assert(!n_net_close(&a, h));
    assert(n_net_status(&a, h, STATUS_OFF, 72) == ASTER_EBADF);
    for (unsigned i = 0; i < 1600; ++i)
        pump();
    close(mqtt_peer);
    mqtt_peer = -1;
    broker_length = 0;
    /* The runtime uses this same cleanup for stop/trap/init failure. */
    memcpy(a.memory + 200, "127.0.0.1", 9);
    memcpy(a.memory + 300, "bridge-test", 11);
    h = guest_open(&a, &req, sizeof(req));
    assert(h > 0);
    broker_connect(&a, h);
    uint64_t retired = a.ctx.network_owner;
    aster_native_release_network(&a.ctx);
    assert(!a.ctx.network_owner);
    broker_packet(14);
    for (unsigned i = 0; i < 1600; ++i)
        pump();
    close(mqtt_peer);
    mqtt_peer = -1;
    assert(!psram_live);
    assert(n_net_status(&a, h, STATUS_OFF, 72) == ASTER_EBADF && a.ctx.network_owner != retired);
    close(broker);
    free(worker_stack);
    free(http_stack);
    puts("MQTT bridge guest boundaries, copy, ownership and exit cleanup OK");
}
