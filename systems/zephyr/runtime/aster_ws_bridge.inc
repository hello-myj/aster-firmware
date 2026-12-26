/* SPDX-License-Identifier: MIT. WebSocket options and error mapping for service 11. */
#if defined(CONFIG_ASTER_WEBSOCKET)
#include "aster_ws.h"
_Static_assert(
    ASTER_WS_STATE_CONNECTING == ASTER_WS_CONNECTING && ASTER_WS_STATE_TLS == ASTER_WS_TLS &&
        ASTER_WS_STATE_UPGRADE == ASTER_WS_UPGRADE && ASTER_WS_STATE_READY == ASTER_WS_READY &&
        ASTER_WS_STATE_CLOSING == ASTER_WS_CLOSING && ASTER_WS_STATE_CLOSED == ASTER_WS_CLOSED &&
        ASTER_WS_STATE_FAILED == ASTER_WS_FAILED && ASTER_WS_STATE_CANCELLED == ASTER_WS_CANCELLED,
    "WS state ABI");

static int32_t ws_error(int rc, const struct aster_ws_snapshot *s)
{
    if (rc >= 0)
        return rc;
    /* Malformed or truncated protocol and bad UTF-8 are one stable domain;
     * a closed client whose buffer is drained reports EPIPE, not clock. */
    if (rc == -EPROTO || rc == -EILSEQ)
        return ASTER_EPROTO;
    if (rc == -ENODATA)
        return ASTER_EPIPE;
    if (rc == -ENOTSUP)
        return ASTER_ENOTSUP;
    if (rc == -EACCES)
        return s && http_certificate_flags(s->tls_verify) ? ASTER_ECERT : ASTER_EPERM;
    if (rc == -EIO && s && s->tls_error && !s->transport_error)
        return ASTER_ETLS;
    return network_error(rc);
}

static int32_t net_ws_open(wasm_exec_env_t env, uint64_t owner, const aster_net_open_hdr_t *hdr,
                           const aster_net_ws_open_t *tail)
{
    char url[ASTER_WS_URL_LIMIT + 1];
    if (hdr->port || (hdr->flags & ~ASTER_NET_WS_HEADERS) ||
        !http_string(env, hdr->target.offset, hdr->target.length, ASTER_WS_URL_LIMIT, url, false))
        return ASTER_EINVAL;
    if (!tail)
        return ws_error(aster_ws_svc_open(owner, url, hdr->timeout_ms), NULL);
    if (!tail->headers.length || tail->headers.length > ASTER_WS_HEADERS_LIMIT)
        return ASTER_EINVAL;
    const void *headers = network_buf(env, tail->headers.offset, tail->headers.length);
    if (!headers)
        return ASTER_EINVAL;
    return ws_error(aster_ws_svc_open_headers(owner, url, hdr->timeout_ms, headers,
                                             tail->headers.length), NULL);
}

static int32_t net_ws_send(wasm_exec_env_t env, uint64_t owner, uint32_t h,
                           const aster_net_io_t *io)
{
    uint32_t opcode = (io->flags >> 8) & 0xffu;
    uint32_t length = io->data.length;
    if (opcode != ASTER_WS_OPCODE_TEXT && opcode != ASTER_WS_OPCODE_BINARY)
        return ASTER_EINVAL;
    if (length > ASTER_WS_MESSAGE_LIMIT)
        return ASTER_EMSGSIZE;
    if (!length && io->data.offset)
        return ASTER_EINVAL;
    const void *data = length ? network_buf(env, io->data.offset, length) : NULL;
    if (length && !data)
        return ASTER_EINVAL;
    return ws_error(aster_ws_svc_send(owner, h, opcode, data, length), NULL);
}
#endif
