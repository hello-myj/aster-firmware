/* SPDX-License-Identifier: MIT
 * Firmware storage and file associations must agree on the public SD tree.
 * Relative paths are canonical even on case-insensitive FAT volumes.
 */
#pragma once
#include <string.h>
#include "../include/aster_utf8.h"

static inline char aster_path_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}

static inline bool aster_path_reserved(const char *p, size_t len, bool root)
{
    char stem[6] = {0};
    size_t n = 0;
    while (n < len && p[n] != '.') {
        if (n >= sizeof(stem) - 1)
            return false;
        stem[n] = aster_path_lower(p[n]);
        n++;
    }
    if (root && len == 5 && !strcmp(stem, "aster"))
        return true;
    if (n == 4 && stem[3] >= '1' && stem[3] <= '9')
        return !memcmp(stem, "com", 3) || !memcmp(stem, "lpt", 3);
    return !strcmp(stem, "con") || !strcmp(stem, "prn") ||
           !strcmp(stem, "aux") || !strcmp(stem, "nul");
}

static inline bool aster_sd_relative(const char *path)
{
    if (!*path || strstr(path, "..") || !aster_utf8_valid(path, strlen(path)))
        return false;
    const char *segment = path;
    for (const char *p = segment;; p++) {
        if (!*p || *p == '/') {
            if (p == segment || p[-1] == '.' || p[-1] == ' ' ||
                aster_path_reserved(segment, (size_t)(p - segment), segment == path))
                return false;
            if (!*p)
                return true;
            segment = p + 1;
        } else if ((unsigned char)*p < 32 || strchr("\\:<>\"|?*", *p)) {
            return false;
        }
    }
}
