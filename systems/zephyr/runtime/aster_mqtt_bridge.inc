/* SPDX-License-Identifier: MIT. Included after network and HTTP helpers. */
#if defined(CONFIG_ASTER_MQTT)
#include "aster_mqtt.h"
_Static_assert(ASTER_MQTT_READY == ASTER_MQTT_STATE_READY &&
                   ASTER_MQTT_CANCELLED == ASTER_MQTT_STATE_CANCELLED,
               "MQTT states ABI");

static int32_t mqtt_error(int rc, const struct aster_mqtt_snapshot *s)
{
    if (rc >= 0)
        return rc;
    if (rc == -ENOENT)
        return ASTER_ENOENT;
    if (rc == -EPROTO)
        return ASTER_EPROTO;
    if (rc == -ENODATA)
        return ASTER_ECLOCK;
    if (rc == -EACCES)
        return s && http_certificate_flags(s->tls_verify) ? ASTER_ECERT : ASTER_EPERM;
    if (rc == -EIO && s && s->tls_error && !s->transport_error)
        return ASTER_ETLS;
    return network_error(rc);
}

static int32_t net_mqtt_open(wasm_exec_env_t env, uint64_t owner, const aster_net_open_hdr_t *hdr,
                             const aster_net_mqtt_open_t *tail)
{
    if (hdr->flags & ~7u)
        return ASTER_EINVAL;
    char host[ASTER_NETWORK_HOST_MAX + 1], client[65], user[129], topic[ASTER_MQTT_TOPIC_LIMIT + 1];
    if (!network_host(env, hdr->target.offset, hdr->target.length, host) ||
        !http_string(env, tail->client_id.offset, tail->client_id.length, 64, client, false) ||
        !http_string(env, tail->username.offset, tail->username.length, 128, user, true) ||
        !http_string(env, tail->will_topic.offset, tail->will_topic.length, 128, topic, true) ||
        tail->password.length > 128 || tail->will_payload.length > 256 ||
        (!tail->password.length && tail->password.offset) ||
        (!tail->will_payload.length && tail->will_payload.offset))
        return ASTER_EINVAL;
    void *password = tail->password.length
                             ? network_buf(env, tail->password.offset, tail->password.length)
                             : NULL;
    void *will = tail->will_payload.length ? network_buf(env, tail->will_payload.offset,
                                                         tail->will_payload.length)
                                           : NULL;
    if ((tail->password.length && !password) || (tail->will_payload.length && !will))
        return ASTER_EINVAL;
    struct aster_mqtt_connect o = {.host = host,
                                   .client_id = client,
                                   .username = tail->username.length ? user : NULL,
                                   .password = password,
                                   .password_length = tail->password.length,
                                   .will_topic = tail->will_topic.length ? topic : NULL,
                                   .will_payload = will,
                                   .will_length = tail->will_payload.length,
                                   .port = hdr->port,
                                   .timeout_ms = hdr->timeout_ms,
                                   .keepalive_s = tail->keepalive_s,
                                   .will_qos = tail->will_qos,
                                   .tls = !!(hdr->flags & ASTER_MQTT_FLAG_TLS),
                                   .reconnect = !!(hdr->flags & ASTER_MQTT_FLAG_RECONNECT),
                                   .will_retain = !!(hdr->flags & ASTER_MQTT_FLAG_WILL_RETAIN)};
    return mqtt_error(aster_mqtt_svc_open(owner, &o), NULL);
}

static int32_t net_mqtt_publish(wasm_exec_env_t env, uint64_t owner, uint32_t h,
                                const aster_net_io_t *io)
{
    char topic[ASTER_MQTT_TOPIC_LIMIT + 1];
    uint32_t length = io->data.length, qos = io->flags & 3u;
    if (length > ASTER_MQTT_PAYLOAD_LIMIT)
        return ASTER_EMSGSIZE;
    if (!http_string(env, io->name.offset, io->name.length, ASTER_MQTT_TOPIC_LIMIT, topic, false) ||
        qos > 1 || (!length && io->data.offset))
        return ASTER_EINVAL;
    void *data = length ? network_buf(env, io->data.offset, length) : NULL;
    if (length && !data)
        return ASTER_EINVAL;
    return mqtt_error(aster_mqtt_svc_publish(owner, h, topic, data, length, qos,
                                            !!(io->flags & 4u)), NULL);
}

static int32_t net_mqtt_subscription(wasm_exec_env_t env, uint64_t owner, uint32_t h,
                                     const aster_net_io_t *io, bool unsubscribe)
{
    char filter[ASTER_MQTT_TOPIC_LIMIT + 1];
    uint32_t qos = unsubscribe ? 0 : io->flags & 3u;
    if (qos > 1 ||
        !http_string(env, io->name.offset, io->name.length, ASTER_MQTT_TOPIC_LIMIT, filter, false))
        return ASTER_EINVAL;
    return mqtt_error(aster_mqtt_svc_subscribe(owner, h, filter, qos, unsubscribe), NULL);
}

static int32_t net_mqtt_operation(uint64_t owner, uint32_t h, aster_net_io_t *io)
{
    int32_t error;
    int rc = aster_mqtt_svc_operation(owner, h, io->aux, &error);
    if (rc)
        return mqtt_error(rc, NULL);
    io->required = (uint32_t)mqtt_error(error, NULL);
    return ASTER_OK;
}
#endif
