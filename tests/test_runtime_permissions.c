/* SPDX-License-Identifier: MIT. Real bridges, host memory and deterministic I/O. */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include "files.c"
#include "audio.c"
#include "apps.c"
#include "sandbox.inc"
#define SVC_PCM 1
static wasm_exec_env_t vm_owner;
#include "pcm_service.inc"

static unsigned char memory[2048];
static wasm_module_inst_t active_instance;
static atomic_bool stop_requested, record_cancelled;
static pthread_mutex_t guard = PTHREAD_MUTEX_INITIALIZER;
static pthread_t vm;
static unsigned closed, closed_dirs, closed_pcm, closed_net, closed_mic, stopped_file, stopped_player;
static void instance_lock(void) { assert(!pthread_mutex_lock(&guard)); }
static void instance_unlock(void) { assert(!pthread_mutex_unlock(&guard)); }
static void aster_idf_audio_cancel_record(bool value) { record_cancelled = value; }
static void stop_locked(int reason, bool interrupt)
{
    assert(reason == ASTER_OK && !interrupt);
    stop_requested = record_cancelled = true;
}
#include "permissions.inc"

wasm_module_inst_t wasm_runtime_get_module_inst(wasm_exec_env_t env)
{
    assert(env == vm_owner);
    return active_instance;
}
bool wasm_runtime_get_app_addr_range(wasm_module_inst_t inst, uint64_t off, uint64_t *a, uint64_t *b)
{
    assert(inst == active_instance);
    if (a)
        *a = 0;
    *b = sizeof(memory);
    return off < sizeof(memory);
}
void *wasm_runtime_addr_app_to_native(wasm_module_inst_t inst, uint64_t off)
{
    assert(inst == active_instance && off < sizeof(memory));
    return memory + off;
}
void aster_storage_app_dir(char *out, size_t size, const char *id)
{
    snprintf(out, size, "/SD:/aster/apps/%s", id);
}
int aster_storage_app_code_dir(char *out, size_t size, const char *id)
{
    aster_storage_app_dir(out, size, id);
    return 0;
}
int aster_storage_mkdir_p(const char *path) { assert(path && *path); return 0; }
int fs_open(struct fs_file_t *f, const char *p, int flags)
{
    assert(f && p[0] && flags);
    return 0;
}
int fs_close(struct fs_file_t *f) { assert(f && pthread_equal(vm, pthread_self())); closed++; return 0; }
int fs_opendir(struct fs_dir_t *d, const char *p) { assert(d && *p); return 0; }
int fs_closedir(struct fs_dir_t *d) { assert(d && pthread_equal(vm, pthread_self())); closed_dirs++; return 0; }
int fs_readdir(struct fs_dir_t *d, struct fs_dirent *e) { assert(d && e); e->name[0] = 0; return 0; }
int aster_fs_read_safe(struct fs_file_t *f, void *p, size_t n) { assert(f && p); return n; }
int aster_fs_write_safe(struct fs_file_t *f, const void *p, size_t n) { assert(f && p); return n; }
int fs_seek(struct fs_file_t *f, off_t off, int whence) { assert(f && !off && !whence); return 0; }

int aster_pcm_open(uint32_t r, uint32_t c, uint32_t cap, uint32_t pre)
{
    assert(r && c && cap && pre);
    return 0;
}
int aster_pcm_write(const void *data, uint32_t n) { assert(data); return n; }
int aster_pcm_status(uint32_t out[8]) { memset(out, 0, 32); return 0; }
int aster_pcm_finish(void) { return 0; }
int aster_pcm_close(void) { assert(pthread_equal(vm, pthread_self())); closed_pcm++; return 0; }
bool aster_sysinfo_has_feature(uint32_t bit) { return bit == ASTER_FEATURE_AUDIO_OUTPUT; }
int aster_device_audio_capture_close(uint32_t h) { assert(h == 42 && record_cancelled); closed_mic++; return 0; }
int aster_plat_audio_get_state(uint32_t *s, uint32_t *n, uint32_t *d, uint32_t *v)
{
    assert(!s && n && !d && !v);
    *n = 2048;
    return 0;
}
int aster_plat_audio_start_path(const char *path) { assert(*path); return 0; }
int aster_plat_audio_stop(void) { stopped_file++; return 0; }
int aster_player_service_control(const aster_player_request_t *request)
{
    if (request->command == ASTER_PLAYER_STOP)
        stopped_player++;
    return 0;
}

#define CMD(...) aster_idf_permissions_command(sizeof((char *[]){__VA_ARGS__}) / sizeof(char *), \
                                               (char *[]){__VA_ARGS__})
static void begin(const char *id, unsigned mask, bool installed)
{
    instance_lock();
    assert(!active_instance);
    stop_requested = record_cancelled = false;
    active_instance = (wasm_module_inst_t)memory;
    vm_owner = (wasm_exec_env_t)memory;
    aster_idf_begin_launch(NULL);
    launch_state.installed = installed;
    permissions_start_locked(id, installed, mask);
    instance_unlock();
}
static void finish(void)
{
    instance_lock();
    active_instance = NULL;
    permissions_end_locked();
    instance_unlock();
    assert(!atomic_load(&effective_permissions) && !policy.pending && !policy.id);
    pcm_release();
    aster_idf_files_revoke(ASTER_PERM_FS);
}
static void safe_point(void)
{
    instance_lock();
    permissions_sync_locked();
    instance_unlock();
}

/* Run an actual serial thread *inside* a blocking service-close interval. */
void network_before(wasm_exec_env_t env);
void network_release(void);
void network_after(wasm_exec_env_t env);
static void *console(void *unused)
{
    (void)unused;
    assert(!CMD("grant", "alpha", "net"));
    assert(!aster_idf_has_permission(ASTER_PERM_NET));
    assert(!CMD("revoke", "alpha", "wifi"));
    return NULL;
}
void aster_idf_network_cleanup(void)
{
    pthread_t serial_thread;
    assert(pthread_equal(vm, pthread_self()));
    assert(!pthread_create(&serial_thread, NULL, console, NULL));
    assert(!pthread_join(serial_thread, NULL));
    network_release();
    closed_net++;
}

static uint32_t open_path(const char *path, bool dir)
{
    strcpy((char *)memory + 8, path);
    int rc = dir ? open_dir(vm_owner, 8, strlen(path), 100)
                 : open_file(vm_owner, 8, strlen(path), ASTER_FS_O_RDWR, 100);
    uint32_t h;
    memcpy(&h, memory + 100, sizeof(h));
    assert(!rc && h);
    return h;
}

static void storage(void)
{
    uint32_t f = open_path("/sd/photo", false), d = open_path("/sd", true);
    uint32_t local = open_path("/data/a", false), assets = open_path("/assets", true);
    strcpy((char *)memory + 8, "/sd/audio");
    assert(!n_audio_start_file(vm_owner, 8, 9));
    aster_player_request_t play = {.size = sizeof(play), .version = 1,
                                   .command = ASTER_PLAYER_PLAY_FILE, .path = "/data/music"};
    memcpy(memory + 256, &play, sizeof(play));
    assert(!n_player_control(vm_owner, 256, sizeof(play)));
    assert(!CMD("revoke", "alpha", "sd"));
    assert(!CMD("grant", "alpha", "sd"));
    assert(!closed && !closed_dirs && !stopped_file && !stopped_player);
    assert(seek_file(vm_owner, f, 0, 0) == ASTER_EPERM);
    assert(read_file(vm_owner, f, 8, 1) == ASTER_EPERM);
    assert(write_file(vm_owner, f, 8, 1) == ASTER_EPERM);
    assert(next_dir(vm_owner, d, 8, 16, 32) == ASTER_EPERM);
    assert(open_file(vm_owner, 8, 9, ASTER_FS_O_RDONLY, 100) == ASTER_EPERM);
    safe_point();
    assert(closed == 1 && closed_dirs == 1 && stopped_file == 1 && !stopped_player);
    assert(read_file(vm_owner, local, 8, 1) == 1 && !next_dir(vm_owner, assets, 8, 16, 32));
    assert(open_path("/sd/photo", false) != f && open_path("/sd", true) != d);
    assert(read_file(vm_owner, f, 8, 1) == ASTER_EBADF);
    assert(close_dir(vm_owner, d) == ASTER_EBADF);
    assert(!CMD("revoke", "alpha", "fs"));
    assert(!CMD("grant", "alpha", "fs"));
    safe_point();
    assert(closed == 3 && closed_dirs == 3 && stopped_player == 1);
    play.command = ASTER_PLAYER_SEEK;
    assert(player_control(&play) == ASTER_EBADF);
    assert(close_file(vm_owner, local) == ASTER_EBADF);
}

#include "launch_cases.inc"

int main(void)
{
    vm = pthread_self();
    assert(CMD("permissions", "alpha") == ASTER_ESTATE);
    begin("alpha", 0xff, true);
    assert(CMD("grant", "beta", "net") == ASTER_ENOENT);
    assert(CMD("grant", "alpha", "mic") == ASTER_EPERM);
    assert(CMD("revoke", "alpha", "camera") == ASTER_EPERM);
    assert(CMD("grant", "alpha", "bogus") == ASTER_EINVAL);
    assert(CMD("revoke", "alpha") == ASTER_EINVAL);
    assert(CMD("permissions", "alpha", "fs") == ASTER_EINVAL);
    aster_pcm_config_t config = {16000, 1, 256, 64};
    uint32_t old, next;
    assert(!service_pcm(vm_owner, ASTER_PCM_OPEN, 0, &config, sizeof(config), &old, 4));
    assert(!CMD("revoke", "alpha", "pcm") && !CMD("grant", "alpha", "pcm"));
    assert(!closed_pcm && service_pcm(vm_owner, ASTER_PCM_FINISH, old, NULL, 0, NULL, 0) == ASTER_EPERM);
    safe_point();
    assert(closed_pcm == 1);
    assert(!service_pcm(vm_owner, ASTER_PCM_OPEN, 0, &config, sizeof(config), &next, 4));
    assert(next != old && service_pcm(vm_owner, ASTER_PCM_CLOSE, old, NULL, 0, NULL, 0) == ASTER_EBADF);
    network_before(vm_owner);
    assert(!CMD("revoke", "alpha", "net"));
    safe_point();
    assert(closed_net == 1 && aster_idf_has_permission(ASTER_PERM_NET));
    network_after(vm_owner);
    assert(!aster_idf_has_permission(ASTER_PERM_WIFI) && policy.pending == ASTER_PERM_WIFI);
    safe_point();
    storage();
    assert(!CMD("revoke", "alpha", "cli") && !CMD("revoke", "alpha", "kv"));
    assert(!aster_idf_has_permission(ASTER_PERM_CLI) && !aster_idf_has_permission(ASTER_PERM_KV));
    strcpy(launch_state.transfer.id, "beta");
    launch_state.pending = true;
    assert(!CMD("revoke", "alpha", "appmgr") && !CMD("grant", "alpha", "appmgr"));
    finish();
    assert(!launch_state.pending && !launch_state.transfer.id[0] && closed_pcm == 2 && closed_net == 1);
    begin("beta", ASTER_PERM_KV, true);
    assert(!CMD("permissions", "beta") && CMD("grant", "alpha", "kv") == ASTER_ENOENT);
    assert(!aster_idf_has_permission(ASTER_PERM_FS | ASTER_PERM_KV));
    finish();
    begin("alpha", 0x3ff, true);
    assert(!CMD("revoke", "alpha", "camera") && !aster_idf_has_permission(ASTER_PERM_CAMERA));
    context.audio_capture_handle = 42;
    context.audio_stream_handle = 77;
    assert(!CMD("revoke", "alpha", "mic") && record_cancelled);
    assert(!CMD("grant", "alpha", "mic") && !aster_idf_has_permission(ASTER_PERM_MIC));
    safe_point();
    assert(!record_cancelled && closed_mic == 1 && !context.audio_capture_handle);
    assert(context.audio_stream_handle == 77 && aster_idf_has_permission(ASTER_PERM_MIC));
    assert(!CMD("revoke", "alpha", "mic"));
    stop_locked(0, false);
    safe_point();
    assert(record_cancelled && CMD("grant", "alpha", "mic") == ASTER_ESTATE);
    finish();
    begin("alpha", 0xff, true);
    assert(aster_idf_has_permission(0xff));
    install_queued = true;
    assert(!CMD("revoke", "alpha", "kv"));
    finish();
    assert(stop_requested);
    begin("alpha", 0xff, false);
    assert(CMD("permissions", "alpha") == ASTER_ESTATE);
    finish();
    launch_cases();
    return 0;
}
