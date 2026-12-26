/* SPDX-License-Identifier: MIT */
#include "aster_idf_update.h"
#include "aster_idf_wifi.h"
#include <assert.h>
#include <stddef.h>

#define CONFIG_ASTER_SYSTEM_OTA 1
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
typedef int esp_err_t;
typedef int esp_netif_t;
typedef int esp_console_repl_t;
typedef int esp_console_dev_uart_config_t;
typedef int esp_console_dev_usb_serial_jtag_config_t;
typedef struct { int task_stack_size; const char *prompt; } esp_console_repl_config_t;
typedef struct { const char *command, *help; int (*func)(int, char **); } esp_console_cmd_t;
#define ESP_CONSOLE_REPL_CONFIG_DEFAULT() {0}
#define ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT() 0
#define ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT() 0
#define esp_console_new_repl_uart new_repl
#define esp_console_new_repl_usb_serial_jtag new_repl
enum { ESP_OK = 0, ESP_FAIL = -1, WIFI_EVENT = 1, IP_EVENT, ESP_EVENT_ANY_ID, IP_EVENT_STA_GOT_IP };
enum fault { GOOD, NVS, NETIF, LOOP, STA, AP, WIFI_HANDLER, IP_HANDLER, SERVICE,
             REPL_CREATE, NULL_REPL, CONSOLE_COMMAND, REPL_START, TRANSFER, UPDATER };
static enum fault failure;
static bool healthy, repl_started, registered;
static esp_netif_t sta, ap, *station;
static esp_console_repl_t console;

static int nvs_flash_init(void) { return failure == NVS; }
static int esp_netif_init(void) { return failure == NETIF; }
static int esp_event_loop_create_default(void) { return failure == LOOP; }
static void aster_idf_clock_init(void) {}
static esp_netif_t *esp_netif_create_default_wifi_sta(void) { return failure == STA ? NULL : &sta; }
static esp_netif_t *esp_netif_create_default_wifi_ap(void) { return failure == AP ? NULL : &ap; }
static void event(void) {}
static int command(int count, char **args) { (void)count; (void)args; return 0; }
static int esp_event_handler_register(int base, int id, void (*callback)(void), void *arg)
{
    assert(callback == event && !arg);
    assert(id == (base == WIFI_EVENT ? ESP_EVENT_ANY_ID : IP_EVENT_STA_GOT_IP));
    return failure == (base == WIFI_EVENT ? WIFI_HANDLER : IP_HANDLER);
}
static int aster_idf_wifi_service_start(esp_netif_t *iface)
{
    assert(iface == &sta);
    return failure == SERVICE ? -2 : 0;
}
static int new_repl(int *dev, esp_console_repl_config_t *config, esp_console_repl_t **repl)
{
    assert(dev && config->task_stack_size >= 16384 && config->prompt);
    *repl = failure == NULL_REPL ? NULL : &console;
    return failure == REPL_CREATE;
}
static int esp_console_cmd_register(const esp_console_cmd_t *cmd)
{
    assert(cmd->func == command);
    return failure == CONSOLE_COMMAND;
}
static int esp_console_start_repl(esp_console_repl_t *repl)
{
    assert(repl == &console);
    repl_started = failure != REPL_START;
    return !repl_started;
}

/* NETWORK */

static int aster_idf_transfer_register(void) { return failure == TRANSFER; }
static bool aster_idf_apps_busy(void) { return false; }
static void aster_app_mgr_files_lock(void) {}
static void aster_app_mgr_files_unlock(void) {}
int aster_idf_update_register(const aster_idf_update_guard_t *guard)
{
    assert(guard->apps_busy == aster_idf_apps_busy);
    assert(guard->files_lock == aster_app_mgr_files_lock);
    assert(guard->files_unlock == aster_app_mgr_files_unlock);
    registered = failure != UPDATER;
    return !registered;
}
void aster_idf_update_boot_check(bool passed) { healthy = passed; }

static void board_start(void)
{
    int apps = 0, audio = 0, scanout = 1, panel_scans = 1;
    struct { int touch_frame; } io = {1};
    /* BOARD */
}

int main(void)
{
    for (failure = GOOD; failure <= UPDATER; failure++) {
        registered = repl_started = false;
        healthy = failure != GOOD;
        board_start();
        assert(registered == (failure != UPDATER));
        assert(healthy == (failure == GOOD));
        if (failure == SERVICE)
            assert(repl_started); /* A working console must not hide a failed worker. */
    }
    /* The S31 caller does not consume the return value. */
    failure = GOOD;
    aster_idf_network_start();
    assert(repl_started);
    return 0;
}
