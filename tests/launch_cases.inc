/* SPDX-License-Identifier: MIT
 * Run the production IDF launch handlers with bounded WAMR memory,
 * the real permission policy and an in-memory installation registry.
 */
static bool exit_pending;
static aster_app_rec_t catalog[] = {
    {.id="alpha", .name="Sender", .perm_mask=0xfffu, .generation=2},
    {.id="viewer", .name="Viewer", .perm_mask=ASTER_PERM_FS | ASTER_PERM_SD,
     .handlers={.count=2, .file_types={"nes","h264"}}, .generation=2},
    {.id="receiver", .perm_mask=ASTER_PERM_IPC, .generation=2},
    {.id="keyboard", .name="Keys", .perm_mask=ASTER_PERM_IME,
     .handlers={.input_method=true}, .generation=2},
    {.id="unavailable", .perm_mask=ASTER_PERM_FS | ASTER_PERM_SD,
     .handlers={.count=1, .file_types={"nes"}}, .unsupported_board=true, .generation=2},
};

bool aster_app_mgr_snapshot(int index, aster_app_rec_t *out)
{
    if ((unsigned)index >= sizeof(catalog) / sizeof(catalog[0])) return false;
    *out = catalog[index];
    return true;
}

bool aster_app_mgr_find_snapshot(const char *id, aster_app_rec_t *out)
{
    for (int i = 0; aster_app_mgr_snapshot(i, out); i++)
        if (!strcmp(id, out->id)) return true;
    return false;
}

int aster_app_mgr_check_launch(const aster_app_rec_t *r)
{
    return r->unsupported_board ? ASTER_ENOTSUP : ASTER_OK;
}

bool aster_idf_exit_pending(void) { return exit_pending || stop_requested; }
void aster_idf_exit_current(int code) { assert(!code); exit_pending = true; }

static void deliver(aster_launch_transfer_t *packet, const char *id)
{
    assert(exit_pending);
    finish();
    assert(aster_idf_take_handoff(packet));
    assert(!aster_idf_take_handoff(packet));
    assert(!strcmp(packet->id, id));
    aster_app_rec_t r;
    assert(aster_app_mgr_find_snapshot(id, &r) && r.generation == packet->generation);
    begin(id, r.perm_mask, true);
    aster_idf_begin_launch(packet);
    exit_pending = false;
}

static aster_launch_t receive_once(void)
{
    aster_launch_t value;
    assert(n_launch_read(vm_owner, 1, sizeof(value)-1) == ASTER_EINVAL);
    assert(n_launch_read(vm_owner, sizeof(memory)-1, sizeof(value)) == ASTER_EINVAL);
    assert(!n_launch_read(vm_owner, 513, sizeof(value)));
    memcpy(&value, memory+513, sizeof(value));
    assert(n_launch_read(vm_owner, 513, sizeof(value)) == ASTER_ENOENT);
    return value;
}

static void launch_cases(void)
{
    aster_launch_transfer_t packet;
    begin("alpha", 0xfff, true);
    assert(n_launch_read(vm_owner, 513, sizeof(aster_launch_t)) == ASTER_ENOENT);
    const char *bad[] = {"/data/a.nes", "/sd/../a.nes", "/sd/./a.nes", "/sd//a.nes",
                         "/sd/dir./a.nes", "/sd/.nes", "/sd/b\\a.nes", "/sd/ASTER/apps/a.nes",
                         "/sd/Con/a.nes", "/sd/a.NES ", "/sd/\xc0\x80.nes"};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        strcpy((char *)memory + 8, bad[i]);
        assert(n_file_open(vm_owner, 8, strlen(bad[i]), 0, 0) == ASTER_EINVAL);
    }
    memset(memory + 8, 'a', 160);
    memcpy(memory + 8, "/sd/", 4);
    memcpy(memory + 164, ".nes", 4);
    assert(n_file_open(vm_owner, 8, 160, 0, 0) == ASTER_EINVAL);
    const char path[] = "/sd/游戏/file.Nes";
    const unsigned len = sizeof(path) - 1;
    memcpy(memory + 8, path, sizeof(path));
    assert(n_file_handler(vm_owner, 8, len, 0, 10) == ASTER_EINVAL);
    assert(!n_file_handler(vm_owner, 8, len, 0, 257));
    assert(!strcmp((char *)memory + 257, "viewer") && !strcmp((char *)memory + 321,"Viewer"));
    assert(n_file_handler(vm_owner, 8, len, 1, 257) == ASTER_ENOENT);
    catalog[4].unsupported_board = false;
    assert(n_file_open(vm_owner, 8, len, 0, 0) == ASTER_EBUSY);
    assert(!n_file_open(vm_owner, 8, len, 257, 6));
    assert(n_file_open(vm_owner, 8, len, 257, 6) == ASTER_EBUSY);
    assert(n_launch_read(vm_owner, 513, 336) == ASTER_ENOENT);
    catalog[4].unsupported_board = true;
    deliver(&packet, "viewer");
    aster_launch_t value = receive_once();
    assert(value.kind == ASTER_LAUNCH_FILE && value.length == len);
    assert(!strcmp(value.sender, "alpha") && !strcmp(value.path, path));
    assert(n_ipc_send(vm_owner, 8, 6, 400, 4) == ASTER_EPERM);
    finish();

    begin("alpha", ASTER_PERM_IPC, true);
    memcpy(memory + 8, "receiver", 8);
    memcpy(memory + 16, "viewer", 6);
    for (unsigned i = 0; i < 256; i++) memory[100+i] = i;
    assert(n_ipc_send(vm_owner, 16, 6, 100, 3) == ASTER_EPERM);
    assert(n_ipc_send(vm_owner, 8, 8, 100, 257) == ASTER_EINVAL);
    assert(n_ipc_send(vm_owner, 8, 8, 100, 0) == ASTER_EINVAL);
    assert(n_ipc_send(vm_owner, 8, 8, 2047, 2) == ASTER_EINVAL);
    assert(!n_ipc_send(vm_owner, 8, 8, 100, 256));
    memset(memory + 100, 0, 256);
    deliver(&packet, "receiver");
    value = receive_once();
    assert(value.kind == ASTER_LAUNCH_MESSAGE && value.length == 256 && !strcmp(value.sender,"alpha"));
    for (unsigned i = 0; i < 256; i++) assert(value.data[i] == i);
    finish();

    begin("alpha", ASTER_PERM_IPC, true);
    assert(!n_ipc_send(vm_owner, 8, 8, 100, 3));
    assert(!CMD("revoke", "alpha", "ipc") && !CMD("grant", "alpha", "ipc"));
    finish();
    assert(!aster_idf_take_handoff(&packet));
    exit_pending = false;
    for (int mode = 0; mode < 4; ++mode) {
        begin("alpha", ASTER_PERM_IME, true);
        assert(!n_ime_list(vm_owner, 0, 20));
        assert(!strcmp((char *)memory+20, "keyboard"));
        assert(n_ime_request(vm_owner, 20, 8, 77, 256) == ASTER_EINVAL);
        assert(!n_ime_request(vm_owner, 20, 8, 77, 6));
        deliver(&packet, "keyboard");
        assert(n_ime_commit(vm_owner, 0, 0) == ASTER_ESTATE);
        value = receive_once();
        assert(value.kind == ASTER_LAUNCH_IME_REQUEST && value.token == 77 && value.limit == 6);
        if (mode == 2) {
            ++catalog[0].generation;
            assert(n_ime_commit(vm_owner, 0, 0) == ASTER_ESTATE);
            --catalog[0].generation;
        } else if (mode == 3) {
            assert(!CMD("revoke", "keyboard", "ime") && !CMD("grant", "keyboard", "ime"));
            safe_point();
            assert(n_ime_commit(vm_owner, 0, 0) == ASTER_ESTATE);
        } else {
            assert(n_ime_commit(vm_owner, 5, 0) == ASTER_EINVAL);
            memcpy(memory + 8, "\xed\xa0\x80", 3);
            assert(n_ime_commit(vm_owner, 8, 3) == ASTER_EINVAL);
            memcpy(memory + 8, "你好!", 7);
            assert(n_ime_commit(vm_owner, 8, 7) == ASTER_EINVAL);
            assert(!n_ime_commit(vm_owner, mode ? 0 : 8, mode ? 0 : 6));
            assert(n_ime_commit(vm_owner, 0, 0) == ASTER_ESTATE);
            deliver(&packet, "alpha");
            value = receive_once();
            assert(value.kind == ASTER_LAUNCH_IME_RESULT && value.token == 77);
            assert(!strcmp(value.sender, "keyboard") && !strcmp(value.text, mode ? "" : "你好"));
        }
        finish();
    }
    begin("alpha", ASTER_PERM_IPC, false);
    memcpy(memory + 8, "receiver", 8);
    assert(n_ipc_send(vm_owner, 8, 8, 100, 1) == ASTER_EPERM);
    finish();
    puts("PASS launch sessions, IPC, IME, generation, file handlers and revocation");
}
