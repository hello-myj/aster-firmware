/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <string.h>

/* Directory names, manifest IDs and handoff destinations have one grammar. */
static inline bool aster_pkg_id_valid(const char *id)
{
    if (!id || !*id || strchr("._-", *id) || strstr(id, ".."))
        return false;
    size_t n = strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-");
    return n && n < 64 && !id[n] && id[n - 1] != '.';
}
