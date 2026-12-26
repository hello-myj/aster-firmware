/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>

/* Board startup and trusted console only. */
typedef struct {
    bool (*apps_busy)(void);
    void (*files_lock)(void);
    void (*files_unlock)(void);
} aster_idf_update_guard_t;

void aster_idf_update_boot_begin(void);
int aster_idf_update_register(const aster_idf_update_guard_t *guard);
void aster_idf_update_boot_check(bool healthy);
