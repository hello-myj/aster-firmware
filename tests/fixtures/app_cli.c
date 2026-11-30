/* SPDX-License-Identifier: MIT */
#include "aster_cli.h"
#include "aster_device.h"
#include "aster_power.h"
#include "aster_sysinfo.h"

#include <assert.h>
#include <errno.h>
#include <string.h>

static int volume = 50;
static int reconnects;
static bool wifi_supported = true;
static int wifi_error;

bool aster_device_has(aster_device_method_t method)
{
    return method != ASTER_DEVICE_METHOD_wifi_reconnect_start || wifi_supported;
}

int aster_device_audio_set_volume(int percent) { volume = percent; return ASTER_OK; }
int aster_device_audio_get_volume(void) { return volume; }
int aster_device_wifi_reconnect_start(void) { reconnects++; return wifi_error; }
bool aster_power_pending(void) { return false; }
int aster_power_last_result(void) { return ASTER_OK; }
void aster_sysinfo_get(aster_system_info_t *info) { strcpy(info->board, "test-board"); }

int main(void)
{
    char output[ASTER_CLI_OUTPUT_MIN] = {0};
#define RUN(command, wifi) aster_cli_dispatch(command, sizeof(command) - 1, output, sizeof(output), wifi)
    assert(RUN("aster sys info", false) == ASTER_OK);
    assert(strstr(output, "board=test-board"));
    assert(RUN("aster ui volume", false) == ASTER_OK && !strcmp(output, "volume=50"));
    assert(RUN("aster ui volume 42", false) == ASTER_OK && volume == 42);
    assert(RUN("aster ui volume 101", false) == ASTER_EINVAL && volume == 42);
    assert(RUN("aster ui volume 5;reboot", false) == ASTER_EINVAL && volume == 42);
    assert(RUN("aster ui volume 5\n", false) == ASTER_EINVAL && volume == 42);
    assert(RUN("aster ui volume 5\0", false) == ASTER_EINVAL && volume == 42);
    assert(RUN("aster wifi reconnect", false) == ASTER_EPERM && reconnects == 0);
    assert(RUN("aster wifi reconnect", true) == ASTER_OK && reconnects == 1);
    wifi_error = -EBUSY;
    assert(RUN("aster wifi reconnect", true) == ASTER_EBUSY);
    wifi_supported = false;
    assert(RUN("aster wifi reconnect", true) == ASTER_ENOTSUP);
    assert(RUN("aster sd format --confirm", true) == ASTER_EPERM);
    assert(RUN("aster power restart", true) == ASTER_EPERM);
    assert(aster_cli_dispatch("aster ui volume 1", 17, output, 1, true) == ASTER_ENOSPC);
    assert(volume == 42);
}
