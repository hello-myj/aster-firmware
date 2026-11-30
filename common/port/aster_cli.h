/* SPDX-License-Identifier: MIT */
#ifndef ASTER_CLI_PORT_H
#define ASTER_CLI_PORT_H

#include <aster/cli.h>
#include <stddef.h>
#include <stdbool.h>

/* A bounded app lease into system commands. Serial administrator commands
 * use their existing console and are outside this table. */
int aster_cli_dispatch(const char *command, size_t length, char *output, size_t capacity,
                       bool wifi_allowed);

#endif
