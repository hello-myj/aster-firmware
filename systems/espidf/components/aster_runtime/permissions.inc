/* SPDX-License-Identifier: MIT
 * Included by runtime.c. instance_guard protects the lifetime and masks.
 * The serial task can deny calls immediately but never touches guest resources.
 */
static struct {
    const char *id;
    bool installed;
    uint32_t declared, wanted, pending;
} policy;
static _Atomic uint32_t effective_permissions;

bool aster_idf_has_permission(uint32_t required)
{
    return required && (atomic_load(&effective_permissions) & required) == required;
}

const char *aster_idf_app_identity(void)
{
    return policy.id ? policy.id : "";
}

static void permissions_start_locked(const char *id, bool installed, uint32_t declared)
{
    policy.id = id; /* run_wasm's identity lives until the worker detaches this instance. */
    policy.installed = installed;
    policy.declared = policy.wanted = declared;
    policy.pending = 0;
    atomic_store(&effective_permissions, declared);
}

int aster_idf_permissions_command(int argc, char **argv)
{
    bool query = argc == 2 && !strcmp(argv[0], "permissions");
    bool grant = argc == 3 && !strcmp(argv[0], "grant");
    bool revoke = argc == 3 && !strcmp(argv[0], "revoke");
    if ((!query && !grant && !revoke) || !argv[1][0])
        return ASTER_EINVAL;
    uint32_t bit = query ? 0 : aster_perm_bit(argv[2]);
    if (!query && !bit)
        return ASTER_EINVAL;

    instance_lock();
    int result = ASTER_OK;
    if (!active_instance || !policy.installed || atomic_load(&stop_requested))
        result = ASTER_ESTATE;
    else if (strcmp(argv[1], policy.id))
        result = ASTER_ENOENT;
    else if (bit && !(bit & policy.declared))
        result = ASTER_EPERM;
    if (result) {
        instance_unlock();
        return result;
    }
    if (revoke) {
        policy.pending |= bit & policy.wanted;
        policy.wanted &= ~bit;
    } else if (grant) {
        policy.wanted |= bit;
    }
    uint32_t declared = policy.declared, pending = policy.pending;
    uint32_t effective = policy.wanted & ~pending;
    atomic_store(&effective_permissions, effective);
#ifndef ASTER_IDF_HOST_TEST
    if (revoke && (bit & pending & ASTER_PERM_MIC))
        aster_idf_audio_cancel_record(true); /* Atomic flag, including blocking record. */
#endif
    instance_unlock();
    printf("PERMISSIONS app=%s declared=0x%02x effective=0x%02x pending=0x%02x\n",
           argv[1], (unsigned)declared, (unsigned)effective, (unsigned)pending);
    return ASTER_OK;
}

extern bool aster_idf_apps_revoke(uint32_t revoked);
#ifndef ASTER_IDF_HOST_TEST
extern void aster_idf_network_cleanup(void);
extern void aster_idf_audio_revoke(uint32_t revoked);
#endif

/* VM task only, between callbacks, with the watchdog disarmed. While a close
 * is in progress, even a new grant cannot undo the pending denial. No guest
 * can acquire another resource for those bits until the old handles retire. */
static void permissions_sync_locked(void)
{
    uint32_t revoked = policy.pending;
    if (!revoked)
        return;
    if (aster_idf_apps_revoke(revoked))
        stop_locked(ASTER_OK, false); /* Install already requested app exit. */
    instance_unlock();
#ifdef SVC_PCM
    if (revoked & ASTER_PERM_PCM)
        pcm_release();
#endif
#ifndef ASTER_IDF_HOST_TEST
    if (revoked & ASTER_PERM_NET)
        aster_idf_network_cleanup();
    if (revoked & (ASTER_PERM_MIC | ASTER_PERM_FS | ASTER_PERM_SD))
        aster_idf_audio_revoke(revoked);
#endif
    if (revoked & (ASTER_PERM_FS | ASTER_PERM_SD))
        aster_idf_files_revoke(revoked);
    instance_lock();
    policy.pending &= ~revoked;
#ifndef ASTER_IDF_HOST_TEST
    if ((revoked & ASTER_PERM_MIC) && !atomic_load(&stop_requested))
        aster_idf_audio_cancel_record(false);
#endif
    atomic_store(&effective_permissions, policy.wanted & ~policy.pending);
}

static void permissions_end_locked(void)
{
    /* Detach before releasing the lock for I/O. A late revoke still has to
     * cancel a pending install, handoff or file playback before VM teardown. */
    policy.installed = false;
    policy.wanted = 0;
    permissions_sync_locked();
    memset(&policy, 0, sizeof(policy));
    atomic_store(&effective_permissions, 0);
}
