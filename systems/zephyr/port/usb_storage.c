/* SPDX-License-Identifier: MIT */
#include "usb_storage.h"
#include "aster_power_ui.h"
#include "aster_storage.h"
#include <errno.h>
#include <string.h>
#include <hal/usb_serial_jtag_ll.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/usb/class/usbd_msc.h>
#include <zephyr/usb/usbd.h>

LOG_MODULE_REGISTER(aster_usb_storage, LOG_LEVEL_INF);

#define SD_DISK "SD"

/* Use the Espressif MSC identity, distinct from the native Serial/JTAG port. */
USBD_DEVICE_DEFINE(sd_reader, DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)), 0x303a, 0x4002);
USBD_DESC_LANG_DEFINE(sd_lang);
USBD_DESC_MANUFACTURER_DEFINE(sd_manufacturer, "Aster");
USBD_DESC_PRODUCT_DEFINE(sd_product, "Aster SD Card Reader");
USBD_DESC_SERIAL_NUMBER_DEFINE(sd_serial);
USBD_CONFIGURATION_DEFINE(sd_config, 0, 250, NULL);
USBD_DEFINE_MSC_LUN(aster_sd, SD_DISK, "Aster", "SD Card Reader", "1.0");

static atomic_t active, connected, exit_requested;
static bool usb_ready;

static void usb_message(struct usbd_context *ctx, const struct usbd_msg *msg)
{
    (void)ctx;
    if (!atomic_get(&active))
        return;
    if (msg->type == USBD_MSG_CONFIGURATION && msg->status)
        atomic_set(&connected, 1);
    else if (msg->type == USBD_MSG_VBUS_REMOVED)
        atomic_set(&exit_requested, 1);
}

void usbd_msc_media_ejected(const char *disk)
{
    if (atomic_get(&active) && !strcmp(disk, SD_DISK)) {
        LOG_INF("Host ejected the SD card");
        atomic_set(&exit_requested, 1);
    }
}

int aster_zephyr_usb_storage_exit(void)
{
    if (!atomic_get(&active))
        return -EINVAL;
    atomic_set(&exit_requested, 1);
    return 0;
}

static int setup_usb(void)
{
    struct usbd_desc_node *const strings[] = {&sd_lang, &sd_manufacturer, &sd_product, &sd_serial};
    for (size_t i = 0; i < ARRAY_SIZE(strings); i++) {
        int err = usbd_add_descriptor(&sd_reader, strings[i]);
        if (err)
            return err;
    }
    int err = usbd_add_configuration(&sd_reader, USBD_SPEED_FS, &sd_config);
    if (!err)
        err = usbd_register_class(&sd_reader, "msc_0", USBD_SPEED_FS, 1);
    if (!err)
        err = usbd_msg_register_cb(&sd_reader, usb_message);
    if (!err)
        err = usbd_init(&sd_reader);
    return err;
}

int aster_zephyr_usb_storage(void *context)
{
    (void)context;
    if (aster_storage_mounted())
        return -EBUSY;
    int err = disk_access_init(SD_DISK);
    if (err)
        return err;
    if (!usb_ready) {
        err = setup_usb();
        if (err)
            goto release_disk;
        usb_ready = true;
    }

    atomic_clear(&connected);
    atomic_clear(&exit_requested);
    atomic_set(&active, 1);
    /* The controllers share a PHY. Give the host a distinct disconnect
     * before Zephyr's DWC2 driver selects the internal PHY for USB-OTG. */
    usb_serial_jtag_ll_phy_enable_pad(false);
    k_msleep(250);
    err = usbd_enable(&sd_reader);
    if (!err) {
        LOG_INF("SD reader active on the native USB port");
        while (!atomic_get(&exit_requested) &&
               !aster_power_ui_usb_tick(atomic_get(&connected),
                   "请用数据线连接电脑和板上的原生 USB Type-C 接口。"))
            k_msleep(20);
        /* Let the host receive the SCSI command status before disconnecting. */
        k_msleep(200);
        err = usbd_disable(&sd_reader);
    }
    atomic_clear(&active);
    usb_serial_jtag_ll_phy_enable_external(false);
    usb_serial_jtag_ll_phy_enable_pad(true);

release_disk:
    {
        int cleanup = disk_access_ioctl(SD_DISK, DISK_IOCTL_CTRL_DEINIT, NULL);
        if (!err)
            err = cleanup;
    }
    return err;
}
