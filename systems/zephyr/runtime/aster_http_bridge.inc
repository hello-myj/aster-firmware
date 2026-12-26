/* SPDX-License-Identifier: MIT. Included after the network bridge helpers. */
#if defined(CONFIG_ASTER_HTTP)
#include "aster_http.h"
_Static_assert(ASTER_HTTP_GET == ASTER_HTTP_METHOD_GET &&
                   ASTER_HTTP_CANCELLED == ASTER_HTTP_STATE_CANCELLED,
               "HTTP ABI enums");

static uint32_t http_certificate_flags(uint32_t raw)
{
    /* Mbed TLS verification bits stay private; UINT32_MAX means not checked. */
    if (raw == UINT32_MAX)
        return 0;
    uint32_t out = raw & 15u;
    if (raw & 0x200u)
        out |= ASTER_HTTP_CERT_FUTURE;
    if (raw & 0x1c000u)
        out |= ASTER_HTTP_CERT_WEAK;
    if (raw & ~(15u | 0x200u | 0x1c000u))
        out |= ASTER_HTTP_CERT_OTHER;
    return out;
}

static int32_t http_error(int rc, const struct aster_http_snapshot *s)
{
    if (rc >= 0)
        return rc;
    if (rc == -ENOENT)
        return ASTER_ENOENT;
    if (rc == -EPROTO)
        return ASTER_EPROTO;
    if (rc == -ELOOP)
        return ASTER_EREDIRECT;
    if (rc == -ENODATA)
        return ASTER_ECLOCK;
    if (rc == -EACCES)
        return s && http_certificate_flags(s->tls_verify) ? ASTER_ECERT : ASTER_EPERM;
    if (rc == -EIO && s && s->tls_error && !s->transport_error)
        return ASTER_ETLS;
    return network_error(rc);
}

static bool http_string(wasm_exec_env_t env, uint32_t off, uint32_t n, uint32_t max, char *out,
                        bool optional)
{
    if (!n) {
        out[0] = 0;
        return optional && !off;
    }
    if (n > max)
        return false;
    uint8_t *p = network_buf(env, off, n);
    if (!p || memchr(p, 0, n))
        return false;
    memcpy(out, p, n);
    out[n] = 0;
    return true;
}

static int32_t net_http_open(wasm_exec_env_t env, uint64_t owner, const aster_net_open_hdr_t *hdr,
                             const aster_net_http_open_t *tail)
{
    char url[ASTER_HTTP_URL_LIMIT + 1], headers[ASTER_HTTP_HEADERS_LIMIT + 1];
    if (hdr->flags || hdr->port ||
        !http_string(env, hdr->target.offset, hdr->target.length, ASTER_HTTP_URL_LIMIT, url, false) ||
        !http_string(env, tail->headers.offset, tail->headers.length, ASTER_HTTP_HEADERS_LIMIT,
                     headers, true) ||
        tail->body.length > ASTER_HTTP_UPLOAD_LIMIT || (!tail->body.length && tail->body.offset))
        return ASTER_EINVAL;
    void *body = tail->body.length ? network_buf(env, tail->body.offset, tail->body.length) : NULL;
    if (tail->body.length && !body)
        return ASTER_EINVAL;
    struct aster_http_options opts = {.method = tail->method,
                                      .url = url,
                                      .headers = headers,
                                      .headers_length = tail->headers.length,
                                      .body = body,
                                      .body_length = tail->body.length,
                                      .timeout_ms = hdr->timeout_ms,
                                      .body_limit = tail->body_limit};
    return http_error(aster_http_svc_start(owner, &opts), NULL);
}

static int32_t net_http_read(uint64_t owner, uint32_t handle, void *p, uint32_t cap)
{
    if (!cap || cap > ASTER_HTTP_READ_LIMIT)
        return ASTER_EINVAL;
    /* Snapshot before read; negative terminal results need stable TLS mapping.
     * A transition between calls returns EAGAIN for a retry, never false EOF. */
    struct aster_http_snapshot snap;
    int rc = aster_http_svc_status(owner, handle, &snap);
    if (rc)
        return http_error(rc, NULL);
    rc = aster_http_svc_read(owner, handle, p, cap);
    if (rc < 0 && rc != -EAGAIN && snap.state < ASTER_HTTP_DONE)
        return ASTER_EAGAIN;
    return http_error(rc, &snap);
}

static int32_t net_http_header(wasm_exec_env_t env, uint64_t owner, uint32_t handle,
                               aster_net_io_t *io, void *out)
{
    char name[ASTER_HTTP_HEADERS_LIMIT + 1];
    if (!http_string(env, io->name.offset, io->name.length, ASTER_HTTP_HEADERS_LIMIT, name, false) ||
        io->data.length > ASTER_HTTP_READ_LIMIT || (!io->data.length && io->data.offset))
        return ASTER_EINVAL;
    for (uint32_t i = 0; i < io->name.length; ++i)
        if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= 'A' && name[i] <= 'Z') ||
              (name[i] >= '0' && name[i] <= '9') || strchr("!#$%&'*+-.^_`|~", name[i])))
            return ASTER_EINVAL;
    size_t n = 0;
    int rc = aster_http_svc_header(owner, handle, name, io->aux, out, io->data.length, &n);
    if (!rc || rc == -EMSGSIZE)
        io->required = (uint32_t)n;
    return rc ? http_error(rc, NULL) : (int32_t)n;
}
#endif
