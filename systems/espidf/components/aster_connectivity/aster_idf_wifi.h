/* SPDX-License-Identifier: MIT */
#pragma once
/* Zero only when networking, the Wi-Fi worker and the running REPL are ready. */
int aster_idf_network_start(void);

void aster_idf_set_app_command(int (*command)(int,char **));
