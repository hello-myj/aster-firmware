/* SPDX-License-Identifier: MIT
 * Six independent WASM imports share the validated service map. Port hooks
 * can mask unsupported operations but cannot add routes to another domain.
 */
#define DOMAIN_ID(gate) DOMAIN_##gate,
enum { DOMAIN_NONE, ASTER_DOMAIN_MAP(DOMAIN_ID) };
#undef DOMAIN_ID

#define SERVICE_BIND(id, label, gate, mask) [id] = {DOMAIN_##gate, mask},
static const struct {
    uint8_t domain;
    uint32_t operations;
} service_map[] = { ASTER_SERVICE_MAP(SERVICE_BIND) };
#undef SERVICE_BIND

static uint32_t service_mask(uint32_t sid)
{
    if (sid >= sizeof(service_map) / sizeof(service_map[0]))
        return 0;
#ifndef SVC_PCM
    if (sid == ASTER_SVC_PCM)
        return 0;
#endif
    uint32_t ops = service_map[sid].operations;
#ifdef SVC_PORT_MASK
    ops &= SVC_PORT_MASK(sid);
#endif
    return ops;
}

static int32_t dispatch_domain(unsigned domain, SVC_PARAMS)
{
    if (domain == DOMAIN_aster_sys_call && route == ASTER_ROUTE(ASTER_SVC_CORE, ASTER_SVC_NOW_MS))
        return (a | b | c | d | e) ? ASTER_EINVAL : (int32_t)SVC_TIME(env);
#ifdef SVC_BENCH
    if (domain == DOMAIN_aster_gfx_call && (route >> 16) == 0xfffe)
        return SVC_BENCH(SVC_ARGS);
#endif
    uint32_t sid = route >> 16;
    uint32_t op = route & 255u;
    if (sid >= sizeof(service_map) / sizeof(service_map[0]) || service_map[sid].domain != domain)
        return ASTER_ENOTSUP;
    if (((route >> 8) & 255u) != ASTER_SVC_MAJOR)
        return ASTER_EABI;
    if (!op || op >= 32 || !(service_mask(sid) & (UINT32_C(1) << op)))
        return ASTER_ENOTSUP;
#ifdef SVC_PERMISSION
    /* Feature discovery is separate from consent to acquire sensor data.
     * Ending and closing a capture must remain possible after revocation. */
    if ((route == ASTER_OP_aster_audio_record || route == ASTER_OP_aster_audio_capture_open ||
         route == ASTER_OP_aster_audio_capture_read) && !SVC_PERMISSION(env, ASTER_PERM_MIC))
        return ASTER_EPERM;
    if ((route == ASTER_OP_aster_cam_read ||
         (sid == ASTER_SVC_CAMERA_STREAM && route != ASTER_OP_aster_cam_stream_close)) &&
        !SVC_PERMISSION(env, ASTER_PERM_CAMERA)) {
#ifdef SVC_CAM_REVOKE
        SVC_CAM_REVOKE(env);
#endif
        return ASTER_EPERM;
    }
#endif
    if (sid >= 3)
        return service_invoke(SVC_ARGS);

    /* Buffer routes have strict pointer/length pairs and disjoint spans. */
    if ((!b != !c) || (!d != !e) ||
        (c && e && (uint64_t)b + c > d && (uint64_t)d + e > b))
        return ASTER_EINVAL;
    const void *input = c ? svc_span(env, b, c) : NULL;
    void *output = e ? svc_span(env, d, e) : NULL;
    if ((c && !input) || (e && !output))
        return ASTER_EINVAL;
#ifdef SVC_PCM
    if (sid == ASTER_SVC_PCM)
        return service_pcm(env, op, a, input, c, output, e);
#endif
    if (op != ASTER_SVC_LOG && a)
        return ASTER_EINVAL;
    switch (op) {
    case ASTER_SVC_QUERY: {
        uint32_t request[3];
        if (c != sizeof(request) || e != sizeof(aster_svc_info_t))
            return ASTER_EINVAL;
        memcpy(request, input, sizeof(request));
        uint32_t mask = service_mask(request[0]);
        if (!mask)
            return ASTER_ENOTSUP;
        if (request[1] != ASTER_SVC_MAJOR || request[2] != 0)
            return ASTER_EABI;
        aster_svc_info_t info = {ASTER_SVC_MAJOR, 0, mask,
            request[0] == ASTER_SVC_CORE ? 256u : request[0] == ASTER_SVC_PCM ? 4096u : 0u};
        memcpy(output, &info, sizeof(info));
        return ASTER_OK;
    }
    case ASTER_SVC_LOG:
        if (a > ASTER_LOG_FATAL || !c || c > 256 || e)
            return ASTER_EINVAL;
        SVC_LOG(env, a, b, c);
        return ASTER_OK;
    case ASTER_SVC_EXIT: {
        int32_t code;
        if (c != sizeof(code) || e)
            return ASTER_EINVAL;
        memcpy(&code, input, sizeof(code));
        SVC_EXIT(env, code);
        return ASTER_OK;
    }
    default:
        return ASTER_ENOTSUP;
    }
}

#define DEFINE_GATE(gate)                                                        \
    static int32_t gate_##gate(SVC_PARAMS)                                       \
    {                                                                            \
        return dispatch_domain(DOMAIN_##gate, SVC_ARGS);                         \
    }
ASTER_DOMAIN_MAP(DEFINE_GATE)
#undef DEFINE_GATE
#ifdef ASTER_IDF_DIRECT_GATES
extern const char aster_idf_gate_signature[];
#define SVC_SIGNATURE aster_idf_gate_signature
#else
#define SVC_SIGNATURE "(iiiiii)i"
#endif
#define NATIVE_GATE(gate) {#gate, (void *)gate_##gate, SVC_SIGNATURE, NULL},
