/* SPDX-License-Identifier: MIT */
#include "aster_cli.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "aster_device.h"
#include "aster_power.h"
#include "aster_sysinfo.h"

static int device_error(int error)
{
    switch (error) {
    case -EBUSY: return ASTER_EBUSY;
    case -ENOENT: return ASTER_ENOENT;
    case -ENODEV: return ASTER_ENODEV;
    case -ENOMEM: return ASTER_ENOMEM;
    case -EINVAL: return ASTER_EINVAL;
    case -ENOTSUP: return ASTER_ENOTSUP;
    case -ENETDOWN: return ASTER_ESTATE;
    case -EAGAIN: return ASTER_EAGAIN;
    case -ETIMEDOUT: return ASTER_ETIMEDOUT;
    default: return ASTER_EIO;
    }
}

static bool parse_percent(const char *text, int *percent)
{
    int value = 0;
    if (!text[0] || strlen(text) > 3)
        return false;
    for (; *text; text++) {
        if (*text < '0' || *text > '9')
            return false;
        value = value * 10 + (*text - '0');
    }
    if (value > 100)
        return false;
    *percent = value;
    return true;
}

int aster_cli_dispatch(const char *command, size_t length, char *output, size_t capacity,
                       bool wifi_allowed)
{
    if (!command || !length || length > ASTER_CLI_COMMAND_MAX || !output)
        return ASTER_EINVAL;
    if (capacity < ASTER_CLI_OUTPUT_MIN)
        return ASTER_ENOSPC;

    char input[ASTER_CLI_COMMAND_MAX + 1];
    for (size_t i = 0; i < length; i++) {
        unsigned char ch = command[i];
        if (ch != '\t' && (ch < ' ' || ch > '~'))
            return ASTER_EINVAL;
        input[i] = (char)ch;
    }
    input[length] = '\0';

    /* Parse exactly one simple command with at most four whitespace-separated
     * tokens. No expansion, quotes, escapes, chaining or shell evaluation. */
    char *argv[4];
    unsigned argc = 0;
    char *next = input;
    while (*next) {
        next += strspn(next, " \t");
        if (!*next)
            break;
        if (argc == sizeof(argv) / sizeof(argv[0]))
            return ASTER_EINVAL;
        argv[argc++] = next;
        next += strcspn(next, " \t");
        if (*next)
            *next++ = '\0';
    }
    if (argc < 3 || strcmp(argv[0], "aster"))
        return ASTER_EPERM;

    int result;
    if (argc == 3 && !strcmp(argv[1], "sys") && !strcmp(argv[2], "info")) {
        aster_system_info_t info = {0};
        aster_sysinfo_get(&info);
        snprintf(output, capacity, "board=%.40s soc=%.24s cpu_hz=%lu cores=%lu abi=%u.%u.%u",
                 info.board, info.soc, (unsigned long)info.cpu_freq_hz, (unsigned long)info.cpu_count,
                 ASTER_ABI_MAJOR, ASTER_ABI_MINOR, ASTER_ABI_PATCH);
    } else if (argc == 3 && !strcmp(argv[1], "power") && !strcmp(argv[2], "status")) {
        snprintf(output, capacity, "pending=%u result=%d", (unsigned)aster_power_pending(),
                 aster_power_last_result());
    } else if (!strcmp(argv[1], "ui") && !strcmp(argv[2], "volume")) {
        if (argc == 4) {
            int percent;
            if (!parse_percent(argv[3], &percent))
                return ASTER_EINVAL;
            if (!aster_device_has(ASTER_DEVICE_METHOD_audio_set_volume))
                return ASTER_ENOTSUP;
            result = aster_device_audio_set_volume(percent);
            if (result < 0)
                return device_error(result);
            result = percent;
        } else {
            if (!aster_device_has(ASTER_DEVICE_METHOD_audio_get_volume))
                return ASTER_ENOTSUP;
            result = aster_device_audio_get_volume();
            if (result < 0)
                return device_error(result);
        }
        snprintf(output, capacity, "volume=%d", result);
    } else if (argc == 3 && !strcmp(argv[1], "wifi") && !strcmp(argv[2], "reconnect")) {
        if (!wifi_allowed)
            return ASTER_EPERM;
        if (!aster_device_has(ASTER_DEVICE_METHOD_wifi_reconnect_start))
            return ASTER_ENOTSUP;
        result = aster_device_wifi_reconnect_start();
        if (result < 0)
            return device_error(result);
        snprintf(output, capacity, "queued=1");
    } else {
        return ASTER_EPERM;
    }
    return ASTER_OK;
}
