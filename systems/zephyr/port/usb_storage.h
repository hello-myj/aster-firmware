/* SPDX-License-Identifier: MIT */
#ifndef ASTER_ZEPHYR_USB_STORAGE_H
#define ASTER_ZEPHYR_USB_STORAGE_H

int aster_zephyr_usb_storage(void *context);
/* UART fallback after ejecting the disk on the host. */
int aster_zephyr_usb_storage_exit(void);

#endif
