/* SPDX-License-Identifier: MIT. Network service 11 request decoding and dispatch.
 * Protocol helpers use the permission-checked, session-owned handle only.
 */
#if IS_ENABLED(CONFIG_ASTER_NET)
_Static_assert(sizeof(aster_net_open_hdr_t) == 40, "net open header");
_Static_assert(sizeof(aster_net_ws_open_t) == 8, "net ws tail");
_Static_assert(sizeof(aster_net_http_open_t) == 24, "net http tail");
_Static_assert(sizeof(aster_net_mqtt_open_t) == 48, "net mqtt tail");
_Static_assert(sizeof(aster_net_info_t) == 44, "net info");
_Static_assert(sizeof(aster_net_status_hdr_t) == 40, "net status header");
_Static_assert(sizeof(aster_net_tcp_status_t) == 32, "net tcp status");
_Static_assert(sizeof(aster_net_http_status_t) == 32, "net http status");
_Static_assert(sizeof(aster_net_mqtt_status_t) == 32, "net mqtt status");
_Static_assert(sizeof(aster_net_ws_status_t) == 16, "net ws status");
_Static_assert(sizeof(aster_net_io_t) == 56, "net io");

static uint32_t net_class_span(uint32_t state, uint32_t ready, uint32_t closing, uint32_t terminal)
{
	if (state >= terminal)
		return ASTER_NET_CLASS_TERMINAL;
	if (closing && state >= closing)
		return ASTER_NET_CLASS_CLOSING;
	if (state >= ready)
		return ASTER_NET_CLASS_READY;
	return ASTER_NET_CLASS_CONNECTING;
}

static int32_t net_end(uint64_t owner, uint32_t proto, uint32_t h, bool close)
{
	if (proto == ASTER_NET_PROTO_TCP || proto == ASTER_NET_PROTO_UDP)
		return network_error(close ? aster_net_close(owner, h) : aster_net_cancel(owner, h));
#if defined(CONFIG_ASTER_HTTP)
	if (proto == ASTER_NET_PROTO_HTTP)
		return http_error(close ? aster_http_svc_close(owner, h)
		                        : aster_http_svc_cancel(owner, h), NULL);
#endif
#if defined(CONFIG_ASTER_MQTT)
	if (proto == ASTER_NET_PROTO_MQTT)
		return mqtt_error(close ? aster_mqtt_svc_close(owner, h)
		                        : aster_mqtt_svc_cancel(owner, h), NULL);
#endif
#if defined(CONFIG_ASTER_WEBSOCKET)
	if (proto == ASTER_NET_PROTO_WS)
		return ws_error(close ? aster_ws_svc_close(owner, h)
		                      : aster_ws_svc_cancel(owner, h), NULL);
#endif
	return ASTER_ENOTSUP;
}

static int32_t n_net_open(wasm_exec_env_t env, uint32_t off, uint32_t size)
{
	uint64_t owner;
	int32_t rc = network_gate(env, &owner);
	if (rc)
		return rc;
	/* Validate the full span before reading either part. Guest offsets may be unaligned. */
	aster_net_open_hdr_t hdr;
	const uint8_t *req = size >= sizeof(hdr) ? network_buf(env, off, size) : NULL;
	if (!req)
		return ASTER_EINVAL;
	memcpy(&hdr, req, sizeof(hdr));
	if (hdr.size != size || hdr.version != ASTER_NET_ABI_VERSION || hdr.reserved0 ||
	    hdr.reserved1)
		return ASTER_EINVAL;
	uint32_t expect = sizeof(hdr);
	if (hdr.proto == ASTER_NET_PROTO_HTTP)
		expect += sizeof(aster_net_http_open_t);
	else if (hdr.proto == ASTER_NET_PROTO_MQTT)
		expect += sizeof(aster_net_mqtt_open_t);
	else if (hdr.proto == ASTER_NET_PROTO_WS && hdr.flags == ASTER_NET_WS_HEADERS)
		expect += sizeof(aster_net_ws_open_t);
	else if (hdr.proto != ASTER_NET_PROTO_TCP && hdr.proto != ASTER_NET_PROTO_UDP &&
	         hdr.proto != ASTER_NET_PROTO_WS)
		return ASTER_ENOTSUP;
	if (size != expect)
		return ASTER_EINVAL;
	int32_t internal;
	if (hdr.proto == ASTER_NET_PROTO_TCP || hdr.proto == ASTER_NET_PROTO_UDP) {
		internal = net_socket_open(env, owner, &hdr);
	}
#if defined(CONFIG_ASTER_WEBSOCKET)
	else if (hdr.proto == ASTER_NET_PROTO_WS) {
		aster_net_ws_open_t tail;
		if (hdr.flags == ASTER_NET_WS_HEADERS)
			memcpy(&tail, req + sizeof(hdr), sizeof(tail));
		internal = net_ws_open(env, owner, &hdr,
		                       hdr.flags == ASTER_NET_WS_HEADERS ? &tail : NULL);
	}
#endif
#if defined(CONFIG_ASTER_HTTP)
	else if (hdr.proto == ASTER_NET_PROTO_HTTP) {
		aster_net_http_open_t tail;
		memcpy(&tail, req + sizeof(hdr), sizeof(tail));
		internal = net_http_open(env, owner, &hdr, &tail);
	}
#endif
#if defined(CONFIG_ASTER_MQTT)
	else if (hdr.proto == ASTER_NET_PROTO_MQTT) {
		aster_net_mqtt_open_t tail;
		memcpy(&tail, req + sizeof(hdr), sizeof(tail));
		internal = net_mqtt_open(env, owner, &hdr, &tail);
	}
#endif
	else
		return ASTER_ENOTSUP;
	if (internal <= 0)
		return internal;
	int32_t pub = net_pub_add(owner, hdr.proto, internal);
	if (pub < 0)
		net_end(owner, hdr.proto, internal, true);
	return pub;
}

static uint32_t net_status_bytes(uint32_t proto)
{
	if (proto == ASTER_NET_PROTO_TCP || proto == ASTER_NET_PROTO_UDP)
		return sizeof(aster_net_status_hdr_t) + sizeof(aster_net_tcp_status_t);
	if (proto == ASTER_NET_PROTO_HTTP)
		return sizeof(aster_net_status_hdr_t) + sizeof(aster_net_http_status_t);
	if (proto == ASTER_NET_PROTO_MQTT)
		return sizeof(aster_net_status_hdr_t) + sizeof(aster_net_mqtt_status_t);
	if (proto == ASTER_NET_PROTO_WS)
		return sizeof(aster_net_status_hdr_t) + sizeof(aster_net_ws_status_t);
	return 0;
}

static int32_t n_net_status(wasm_exec_env_t env, uint32_t handle, uint32_t off, uint32_t size)
{
	struct net_pub *entry;
	int32_t rc = net_resolve(env, handle, &entry);
	if (rc)
		return rc;
	uint64_t owner = entry->owner;
	uint32_t proto = entry->proto, internal = entry->internal;
	uint32_t need = net_status_bytes(proto);
	uint8_t *p = need && size >= need ? network_buf(env, off, need) : NULL;
	struct {
		aster_net_status_hdr_t header;
		union {
			aster_net_tcp_status_t tcp;
			aster_net_http_status_t http;
			aster_net_mqtt_status_t mqtt;
			aster_net_ws_status_t ws;
		} tail;
	} out = {0};
	if (!p || need > sizeof(out))
		return ASTER_EINVAL;
	aster_net_status_hdr_t *h = &out.header;
	h->size = need;
	h->version = ASTER_NET_ABI_VERSION;
	h->proto = proto;
	if (proto == ASTER_NET_PROTO_TCP || proto == ASTER_NET_PROTO_UDP) {
		struct aster_net_snapshot s;
		rc = aster_net_snapshot(owner, internal, &s);
		if (rc)
			return network_error(rc);
		h->proto_state = s.state;
		h->error = network_error(s.error);
		h->tx_queued = s.tx_queued;
		h->rx_queued = s.rx_queued;
		h->state_class =
		        net_class_span(s.state, ASTER_NETWORK_READY, 0, ASTER_NETWORK_FAILED);
		aster_net_tcp_status_t *t = &out.tail.tcp;
		t->kind = s.kind;
		t->phase = s.phase;
		t->dropped = s.dropped;
		t->local_port = s.local_port;
		t->tx_bytes = s.tx_bytes;
		t->rx_bytes = s.rx_bytes;
		memcpy(p, &out, need);
		return ASTER_OK;
	}
#if defined(CONFIG_ASTER_HTTP)
	if (proto == ASTER_NET_PROTO_HTTP) {
		struct aster_http_snapshot s;
		rc = aster_http_svc_status(owner, internal, &s);
		if (rc)
			return http_error(rc, NULL);
		h->proto_state = s.state;
		h->error = http_error(s.error, &s);
		h->rx_queued = s.queued;
		h->certificate_flags = http_certificate_flags(s.tls_verify);
		h->state_class =
		        net_class_span(s.state, ASTER_HTTP_STATE_HEADERS, 0, ASTER_HTTP_STATE_DONE);
		aster_net_http_status_t *t = &out.tail.http;
		t->http_status = s.status;
		t->redirects = s.redirects;
		t->flags = (s.headers_ready ? ASTER_HTTP_FLAG_HEADERS : 0) |
		           (s.has_length ? ASTER_HTTP_FLAG_LENGTH : 0) |
		           (s.tls ? ASTER_HTTP_FLAG_TLS : 0);
		t->received = s.received;
		t->content_length = s.content_length;
		memcpy(p, &out, need);
		return ASTER_OK;
	}
#endif
#if defined(CONFIG_ASTER_MQTT)
	if (proto == ASTER_NET_PROTO_MQTT) {
		struct aster_mqtt_snapshot s;
		rc = aster_mqtt_svc_status(owner, internal, &s);
		if (rc)
			return mqtt_error(rc, NULL);
		h->proto_state = s.state;
		h->error = mqtt_error(s.error, &s);
		h->tx_queued = s.queued;
		h->rx_queued = s.pending;
		h->certificate_flags = http_certificate_flags(s.tls_verify);
		h->state_class = s.state == ASTER_MQTT_STATE_READY    ? ASTER_NET_CLASS_READY
		                 : s.state >= ASTER_MQTT_STATE_FAILED ? ASTER_NET_CLASS_TERMINAL
		                                                      : ASTER_NET_CLASS_CONNECTING;
		aster_net_mqtt_status_t *t = &out.tail.mqtt;
		t->reconnects = s.reconnects;
		t->subscriptions = s.subscriptions;
		t->received = s.received;
		t->sent = s.sent;
		t->connack = s.connack;
		t->last_operation = s.last_operation;
		t->last_operation_kind = s.last_operation_kind;
		t->operation_error = mqtt_error(s.operation_error, NULL);
		memcpy(p, &out, need);
		return ASTER_OK;
	}
#endif
#if defined(CONFIG_ASTER_WEBSOCKET)
	if (proto == ASTER_NET_PROTO_WS) {
		struct aster_ws_snapshot s;
		rc = aster_ws_svc_status(owner, internal, &s);
		if (rc)
			return ws_error(rc, NULL);
		h->proto_state = s.state;
		h->error = ws_error(s.error, &s);
		h->tx_queued = s.pending;
		h->rx_queued = s.queued;
		h->certificate_flags = http_certificate_flags(s.tls_verify);
		h->state_class = net_class_span(s.state, ASTER_WS_STATE_READY,
		                                ASTER_WS_STATE_CLOSING, ASTER_WS_STATE_CLOSED);
		aster_net_ws_status_t *t = &out.tail.ws;
		t->received = s.received;
		t->sent = s.sent;
		t->close_code = s.close_code;
		memcpy(p, &out, need);
		return ASTER_OK;
	}
#endif
	return ASTER_ENOTSUP;
}

static bool net_overlap(aster_string_t a, aster_string_t b)
{
	return a.length && b.length && (uint64_t)a.offset < (uint64_t)b.offset + b.length &&
	       (uint64_t)b.offset < (uint64_t)a.offset + a.length;
}

static int32_t n_net_io(wasm_exec_env_t env, uint32_t handle, uint32_t op, uint32_t off,
                        uint32_t size)
{
	struct net_pub *entry;
	int32_t rc = net_resolve(env, handle, &entry);
	if (rc)
		return rc;
	uint64_t owner = entry->owner;
	uint32_t proto = entry->proto, internal = entry->internal;
	aster_net_io_t io;
	uint8_t *back = size >= sizeof(io) ? network_buf(env, off, sizeof(io)) : NULL;
	if (!back)
		return ASTER_EINVAL;
	memcpy(&io, back, sizeof(io));
	if (io.size < sizeof(io) || io.version != ASTER_NET_ABI_VERSION)
		return ASTER_EINVAL;

	/* Reject invalid or aliased output before any service consumes queued data. */
	aster_string_t descriptor = {off, sizeof(io)};
	void *data = NULL;
	if (op == ASTER_NET_OP_RECV || (proto == ASTER_NET_PROTO_HTTP && op == ASTER_NET_OP_HEADER)) {
		if (io.data.length) {
			data = network_buf(env, io.data.offset, io.data.length);
			if (!data || net_overlap(io.data, descriptor))
				return ASTER_EINVAL;
		}
	}
	if (proto == ASTER_NET_PROTO_TCP || proto == ASTER_NET_PROTO_UDP) {
		if (op == ASTER_NET_OP_SEND)
			return net_socket_send(env, owner, internal, &io);
		if (op != ASTER_NET_OP_RECV)
			return ASTER_ENOTSUP;
		if (io.data.length > ASTER_NETWORK_IO_MAX)
			return ASTER_EINVAL;
		size_t required = 0;
		uint32_t ip = 0;
		uint16_t port = 0;
		rc = aster_net_recv(owner, internal, data, io.data.length, &required, &ip, &port);
		io.required = (uint32_t)required;
		io.port = port;
		if (rc >= 0 && port)
			zsock_inet_ntop(AF_INET, &ip, io.ipv4, sizeof(io.ipv4));
		memcpy(back, &io, sizeof(io));
		return network_error(rc);
	}
#if defined(CONFIG_ASTER_HTTP)
	if (proto == ASTER_NET_PROTO_HTTP) {
		if (op == ASTER_NET_OP_RECV) {
			rc = net_http_read(owner, internal, data, io.data.length);
			if (rc >= 0)
				io.required = (uint32_t)rc;
		} else if (op == ASTER_NET_OP_HEADER) {
			rc = net_http_header(env, owner, internal, &io, data);
		} else
			return ASTER_ENOTSUP;
		if (rc >= 0 || rc == ASTER_EMSGSIZE)
			memcpy(back, &io, sizeof(io));
		return rc;
	}
#endif
#if defined(CONFIG_ASTER_MQTT)
	if (proto == ASTER_NET_PROTO_MQTT) {
		if (op == ASTER_NET_OP_SEND)
			return net_mqtt_publish(env, owner, internal, &io);
		if (op == ASTER_NET_OP_SUBSCRIBE || op == ASTER_NET_OP_UNSUBSCRIBE)
			return net_mqtt_subscription(env, owner, internal, &io,
			                             op == ASTER_NET_OP_UNSUBSCRIBE);
		if (op == ASTER_NET_OP_OPERATION) {
			rc = net_mqtt_operation(owner, internal, &io);
			if (!rc)
				memcpy(back, &io, sizeof(io));
			return rc;
		}
		if (op != ASTER_NET_OP_RECV)
			return ASTER_ENOTSUP;
		void *topic = network_buf(env, io.name.offset, io.name.length);
		if (!topic || net_overlap(io.name, descriptor) || net_overlap(io.name, io.data))
			return ASTER_EINVAL;
		struct aster_mqtt_message m;
		rc = aster_mqtt_svc_recv(owner, internal, &m);
		if (rc) {
			if (rc == -EAGAIN)
				return ASTER_EAGAIN;
			struct aster_mqtt_snapshot s;
			int sr = aster_mqtt_svc_status(owner, internal, &s);
			if (sr == -EAGAIN)
				return ASTER_EAGAIN;
			return mqtt_error(rc, sr ? NULL : &s);
		}
		uint32_t tlen = (uint32_t)strlen(m.topic);
		if (io.name.length < tlen || io.data.length < m.length) {
			io.required = m.length;
			memcpy(back, &io, sizeof(io));
			return ASTER_EMSGSIZE;
		}
		memcpy(topic, m.topic, tlen);
		if (m.length)
			memcpy(data, m.data, m.length);
		io.required = m.length;
		io.port = tlen;
		io.flags = m.qos | (m.retain ? 4u : 0) | (m.dup ? 8u : 0);
		memcpy(back, &io, sizeof(io));
		return ASTER_OK;
	}
#endif
#if defined(CONFIG_ASTER_WEBSOCKET)
	if (proto == ASTER_NET_PROTO_WS) {
		if (op == ASTER_NET_OP_SEND)
			return net_ws_send(env, owner, internal, &io);
		if (op != ASTER_NET_OP_RECV)
			return ASTER_ENOTSUP;
		size_t n = 0;
		unsigned opcode = 0;
		rc = aster_ws_svc_recv(owner, internal, data, io.data.length, &n, &opcode);
		if (rc) {
			if (rc == -EAGAIN)
				return ASTER_EAGAIN;
			struct aster_ws_snapshot s;
			int sr = aster_ws_svc_status(owner, internal, &s);
			return ws_error(rc, sr ? NULL : &s);
		}
		io.required = (uint32_t)n;
		io.flags = (io.flags & 0xffu) | (opcode << 8);
		memcpy(back, &io, sizeof(io));
		return ASTER_OK;
	}
#endif
	return ASTER_ENOTSUP;
}

static int32_t n_net_cancel(wasm_exec_env_t env, uint32_t handle)
{
	struct net_pub *entry;
	int32_t rc = net_resolve(env, handle, &entry);
	return rc ? rc : net_end(entry->owner, entry->proto, entry->internal, false);
}

static int32_t n_net_close(wasm_exec_env_t env, uint32_t handle)
{
	struct net_pub *entry;
	int32_t rc = net_resolve(env, handle, &entry);
	if (rc)
		return rc;
	rc = net_end(entry->owner, entry->proto, entry->internal, true);
	if (!rc)
		entry->used = 0;
	return rc;
}
#else
/* Keep the six service routes callable in builds without networking. */
static int32_t net_unsupported(wasm_exec_env_t env, ...)
{
	(void)env;
	return ASTER_ENOTSUP;
}
#define n_net_info net_unsupported
#define n_net_open net_unsupported
#define n_net_status net_unsupported
#define n_net_io net_unsupported
#define n_net_cancel net_unsupported
#define n_net_close net_unsupported
#endif
