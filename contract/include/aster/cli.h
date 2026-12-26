/* SPDX-License-Identifier: MIT */
#ifndef ASTER_CLI_H
#define ASTER_CLI_H

#include "services.h"

#define ASTER_CLI_COMMAND_MAX 96u
#define ASTER_CLI_OUTPUT_MIN 192u

/* Execute one approved Aster command. The command length excludes NUL.
 * Returns ASTER_OK or a negative ASTER error. On success output is NUL-terminated.
 * Requires the "cli" manifest permission. Individual commands may require
 * additional permissions. See the SDK manual for commands and their results.
 */
ASTER_API(3, 1, 4, int32_t, aster_cli_exec,
	  (const char *command, uint32_t length, char *output, uint32_t capacity), (command, length, output, capacity));

#endif
