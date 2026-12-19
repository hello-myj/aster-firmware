/* SPDX-License-Identifier: MIT */
#ifndef ASTER_IDF_SCREENSHOT_H
#define ASTER_IDF_SCREENSHOT_H

#include <stdbool.h>

int aster_idf_screenshot_command(const char *page);
void aster_idf_screenshot_poll(bool allow_page);

#endif
