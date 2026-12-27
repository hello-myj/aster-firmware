/*
 * SPDX-FileCopyrightText: Copyright 2026 OSPTEK
 * Modifications: Aster hardware diagnostic, configurable pins and RGB565 color bars.
 * Source: supplied display-tft-3.95inch-480x480-main.zip,
 * examples/esp32p4-st7102-mipi-bringup/main/main.c
 * SPDX-License-Identifier: CC-BY-4.0
 *
 * https://github.com/osptek
 */

#include "aster_idf_audio.h"
#include "aster_audio_output.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <stdio.h>
#include "aster_idf_runtime.h"
#include "aster_device.h"
#include "aster_os.h"
#include "aster_services.h"
#include "aster_network.h"
#include "aster_idf_wifi.h"
#include "aster_idf_apps.h"
#if CONFIG_ASTER_SYSTEM_OTA
#include "aster_idf_update.h"
#include "aster_app_mgr.h"
#endif
#include "aster_power.h"
#include "storage.h"
#include "transfer.h"
#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "control_bus.h"
#include "lcd_pages.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_mipi_dsi.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_ldo_regulator.h"

#include "esp_lcd_st7102.h"
#include "esp_lcd_touch_st7123.h"
#include "bootloader_random.h"

/* LCD size */
#define EXAMPLE_LCD_H_RES CONFIG_ASTER_DISPLAY_WIDTH
#define EXAMPLE_LCD_V_RES CONFIG_ASTER_DISPLAY_HEIGHT

#define MIPI_DPI_PX_FORMAT LCD_COLOR_FMT_RGB565
#define BSP_LCD_COLOR_DEPTH 16

// “VDD_MIPI_DPHY”应供电 2.5V，可从内部 LDO 稳压器或外部 LDO 芯片获取电源
#define EXAMPLE_MIPI_DSI_PHY_PWR_LDO_CHAN 3 // LDO_VO3 连接至 VDD_MIPI_DPHY
#define EXAMPLE_MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL 1
#define EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL !EXAMPLE_LCD_BK_LIGHT_ON_LEVEL

#define EXAMPLE_PIN_NUM_BK_LIGHT CONFIG_ASTER_P4_BACKLIGHT_GPIO
#define EXAMPLE_PIN_NUM_LCD_RST CONFIG_ASTER_P4_LCD_RESET_GPIO

/* Touch settings */
#define EXAMPLE_TOUCH_I2C_CLK_HZ (CONFIG_ASTER_P4_TOUCH_I2C_HZ)

/* LCD touch pins */
#define EXAMPLE_TOUCH_RST (CONFIG_ASTER_P4_TOUCH_RESET_GPIO)
#define EXAMPLE_TOUCH_INT (CONFIG_ASTER_P4_TOUCH_INT_GPIO)

static const char *TAG = "aster_p4";

/* LCD IO and panel */
static esp_lcd_panel_handle_t lcd_panel = NULL;
static esp_lcd_panel_io_handle_t io_handle = NULL;
static esp_lcd_touch_handle_t touch_handle = NULL;
static esp_lcd_panel_io_handle_t touch_io;
static uint8_t *scanout;
static bool repaint_scanout, ui_pending;
static uint32_t copy_errors, copy_recoveries;
static p4_lcd_pages_t display_pages;
static uint32_t published_frames, deferred_frames, publish_errors, copied_bytes;
_Static_assert(EXAMPLE_LCD_V_RES <= 64 * P4_LCD_BAND, "Display exceeds damage tracking capacity");

static const uint8_t *capture_scanout(void)
{
    return repaint_scanout || ui_pending ? NULL : scanout;
}

static void example_bsp_enable_dsi_phy_power(void)
{
    // 打开 MIPI DSI PHY 的电源，使其从“无电”状态进入“关机”状态
    esp_ldo_channel_handle_t ldo_mipi_phy = NULL;
#ifdef EXAMPLE_MIPI_DSI_PHY_PWR_LDO_CHAN
    esp_ldo_channel_config_t ldo_mipi_phy_config = {
        .chan_id = EXAMPLE_MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = EXAMPLE_MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo_mipi_phy_config, &ldo_mipi_phy));
    ESP_LOGI(TAG, "MIPI DSI PHY Powered on");
#endif
}

/* OSPTEK P4C5 backlight wiring; other ESP32-P4 boards supply their own IO callback. */
static int osptek_backlight(bool on, uint8_t level)
{
    static bool ready;
    esp_err_t r;
    if (!ready) {
        ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE,
                                     .duty_resolution = LEDC_TIMER_8_BIT,
                                     .timer_num = LEDC_TIMER_1,
                                     .freq_hz = 5000,
                                     .clk_cfg = LEDC_AUTO_CLK};
        r = ledc_timer_config(&timer);
        if (r)
            return ASTER_EIO;
        ledc_channel_config_t channel = {.gpio_num = CONFIG_ASTER_P4_BACKLIGHT_GPIO,
                                         .speed_mode = LEDC_LOW_SPEED_MODE,
                                         .channel = LEDC_CHANNEL_0,
                                         .timer_sel = LEDC_TIMER_1,
                                         .duty = on ? level : 0};
        r = ledc_channel_config(&channel);
        if (r)
            return ASTER_EIO;
        ready = true;
    }
    r = ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, on ? level : 0);
    if (!r)
        r = ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    return r ? ASTER_EIO : 0;
}

static void example_bsp_init_lcd_backlight(void)
{
#if EXAMPLE_PIN_NUM_BK_LIGHT >= 0
    gpio_config_t bk_gpio_config = {.mode = GPIO_MODE_OUTPUT,
                                    .pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_BK_LIGHT};
    ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));
#endif
}

static void example_bsp_set_lcd_backlight(uint32_t level)
{
#if EXAMPLE_PIN_NUM_BK_LIGHT >= 0
    gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, level);
#endif
}

static const st7102_lcd_init_cmd_t lcd_init_cmds[] = {
    //  {cmd, { data }, data_size, delay_ms}
    {0x99, (uint8_t[]){0x71, 0x02, 0xa2}, 3, 0},
    {0x99, (uint8_t[]){0x71, 0x02, 0xa3}, 3, 0},
    {0x99, (uint8_t[]){0x71, 0x02, 0xa4}, 3, 0},
    {0xB0, (uint8_t[]){0x22, 0x61, 0x1E, 0x61, 0x2F, 0x39, 0x39}, 7, 0},
    {0xB7, (uint8_t[]){0x46, 0x46}, 2, 0},
    {0xBF, (uint8_t[]){0x50, 0x50}, 2, 0},
    {0xD7, (uint8_t[]){0x00, 0x0C, 0x80, 0x08, 0xF0, 0xF0}, 6, 0},
    {0xA3, (uint8_t[]){0x40, 0x03, 0x80, 0x00, 0x44, 0x00, 0x00, 0x00, 0x00, 0x04, 0x6F,
                       0x6F, 0x00, 0x1A, 0x00, 0x45, 0x05, 0x00, 0x00, 0x00, 0x00, 0x46,
                       0x00, 0x00, 0x12, 0x20, 0x52, 0x00, 0x05, 0x00, 0x00, 0xFF},
     32, 0},
    {0xA6, (uint8_t[]){0x08, 0x00, 0x24, 0x55, 0x35, 0x00, 0x76, 0x40, 0x58, 0x58, 0x00,
                       0x24, 0x55, 0x00, 0x00, 0x40, 0x40, 0x58, 0x58, 0x02, 0xAC, 0x51,
                       0x00, 0xCC, 0x40, 0x40, 0x58, 0x58, 0x00, 0xAC, 0x11, 0x00, 0x00,
                       0x40, 0x40, 0x58, 0x58, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00},
     44, 0},
    {0xA7, (uint8_t[]){0x19, 0x19, 0x00, 0x64, 0x40, 0x07, 0x16, 0x40, 0x00, 0x44, 0x43, 0x58,
                       0x58, 0x00, 0x64, 0x40, 0x25, 0x34, 0x00, 0x00, 0x42, 0x41, 0x58, 0x58,
                       0x00, 0x64, 0x40, 0x4B, 0x5A, 0x00, 0x00, 0x42, 0x41, 0x58, 0x58, 0x00,
                       0x24, 0x40, 0x69, 0x78, 0x00, 0x00, 0x40, 0x40, 0x58, 0x58, 0x00, 0x44},
     48, 0},
    {0xAC, (uint8_t[]){0x00, 0x1C, 0x04, 0x1A, 0x19, 0x1B, 0x1B, 0x18, 0x06, 0x13, 0x19, 0x11, 0x1B,
                       0x08, 0x18, 0x0A, 0x01, 0x1C, 0x04, 0x1A, 0x19, 0x01, 0x1B, 0x18, 0x06, 0x12,
                       0x19, 0x10, 0x1B, 0x09, 0x18, 0x0B, 0xBF, 0xAA, 0xBF, 0xAA, 0x00},
     37, 0},
    {0xAD, (uint8_t[]){0xCC, 0x40, 0x46, 0x11, 0x04, 0x6F, 0x6F}, 7, 0},
    {0xE8,
     (uint8_t[]){0x30, 0x07, 0x05, 0x74, 0x74, 0x9C, 0x00, 0xE2, 0x04, 0x00, 0x00, 0x00, 0x00,
                 0xEF},
     14, 0},
    {0x75, (uint8_t[]){0x03, 0x04}, 2, 0},
    {0xE7, (uint8_t[]){0x8B, 0x3C, 0x00, 0x0C, 0xF0, 0x5D, 0x00, 0x5D, 0x00, 0x5D, 0x00,
                       0x5D, 0x00, 0xFF, 0x00, 0x08, 0x7B, 0x00, 0x00, 0xC8, 0x6A, 0x5A,
                       0x08, 0x1A, 0x3C, 0x00, 0xA1, 0x01, 0x8C, 0x01, 0x7F, 0xF0, 0x22},
     33, 0},
    {0xE9, (uint8_t[]){0x3C, 0x7F, 0x08, 0x07, 0x1A, 0x7A, 0x22, 0x1A, 0x33}, 9, 0},
    {0xC8, (uint8_t[]){0x00, 0x00, 0x15, 0x26, 0x44, 0x00, 0x78, 0x03, 0xBE, 0x06, 0x11, 0x1C, 0x09,
                       0x8A, 0x03, 0x21, 0xD4, 0x01, 0x11, 0x0F, 0x22, 0x4A, 0x0F, 0x8F, 0x0A, 0x32,
                       0xF0, 0x0A, 0x41, 0x0D, 0xF3, 0x80, 0x0D, 0xAE, 0xC5, 0x03, 0xC4},
     37, 0},
    {0xC9, (uint8_t[]){0x00, 0x00, 0x15, 0x26, 0x44, 0x00, 0x78, 0x03, 0xBE, 0x06, 0x11, 0x1C, 0x09,
                       0x8A, 0x03, 0x21, 0xD4, 0x01, 0x11, 0x0F, 0x22, 0x4A, 0x0F, 0x8F, 0x0A, 0x32,
                       0xF0, 0x0A, 0x41, 0x0D, 0xF3, 0x80, 0x0D, 0xAE, 0xC5, 0x03, 0xC4},
     37, 0},
    {0x11, (uint8_t[]){0x00}, 0, 120},
    {0x29, (uint8_t[]){0x00}, 0, 20},
};

static DRAM_ATTR uint32_t panel_scans;
static uint32_t scan_start, touch_reads, touch_idle, touch_errors;
static int64_t scan_since;

static bool IRAM_ATTR lcd_refresh_done(esp_lcd_panel_handle_t panel,
                                       esp_lcd_dpi_panel_event_data_t *event, void *user)
{
    (void)panel;
    (void)event;
    (void)user;
    __atomic_fetch_add(&panel_scans, 1, __ATOMIC_RELAXED);
    return false;
}

static void display_perf_reset(void)
{
    scan_start = __atomic_load_n(&panel_scans, __ATOMIC_RELAXED);
    scan_since = esp_timer_get_time();
    touch_reads = touch_idle = touch_errors = 0;
    copy_errors = copy_recoveries = 0;
    published_frames = deferred_frames = publish_errors = copied_bytes = 0;
}

static void display_perf_report(void)
{
    uint32_t scans = __atomic_load_n(&panel_scans, __ATOMIC_RELAXED) - scan_start;
    uint64_t elapsed = esp_timer_get_time() - scan_since;
    printf(
        "LCD SCAN hz_x10=%llu scans=%lu elapsed_ms=%llu touch_i2c_hz=%u reads=%lu idle_skip=%lu errors=%lu\n",
        (unsigned long long)(elapsed ? (uint64_t)scans * 10000000 / elapsed : 0),
        (unsigned long)scans, (unsigned long long)(elapsed / 1000),
        (unsigned)EXAMPLE_TOUCH_I2C_CLK_HZ, (unsigned long)touch_reads, (unsigned long)touch_idle,
        (unsigned long)touch_errors);
    printf("LCD COPY errors=%lu recovered=%lu pending=%u pages=%u submitted=%lu "
           "deferred=%lu failed=%lu copied=%lu\n",
           (unsigned long)copy_errors, (unsigned long)copy_recoveries,
           (unsigned)(repaint_scanout || ui_pending),
           (unsigned)P4_LCD_PAGES, (unsigned long)published_frames, (unsigned long)deferred_frames,
           (unsigned long)publish_errors, (unsigned long)copied_bytes);
}

static esp_err_t app_lcd_init(void)
{
    esp_err_t ret = ESP_OK;

    example_bsp_enable_dsi_phy_power();
    example_bsp_init_lcd_backlight();
    example_bsp_set_lcd_backlight(EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL);

    // 首先创建 MIPI DSI 总线，它还将初始化 DSI PHY
    esp_lcd_dsi_bus_handle_t mipi_dsi_bus;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = 2, /* IDF selects XTAL for rev3 and the legacy source for pre3. */
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = 620,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &mipi_dsi_bus), err, TAG, "LCD init failed");

    ESP_LOGI(TAG, "Install MIPI DSI LCD control panel");
    // 我们使用DBI接口发送LCD命令和参数
    esp_lcd_dbi_io_config_t dbi_config = ST7102_MIPI_PANEL_IO_DBI_CONFIG();

    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(mipi_dsi_bus, &dbi_config, &io_handle), err, TAG,
                      "LCD init failed");

    /* ST7102 会在 new_panel 时立刻 DBI 读 ID；须先释放/复位 RST，否则读 FIFO 会空转卡死 */
#if EXAMPLE_PIN_NUM_LCD_RST >= 0
    gpio_config_t lcd_rst_gpio_config = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_LCD_RST,
    };
    ESP_GOTO_ON_ERROR(gpio_config(&lcd_rst_gpio_config), err, TAG, "LCD RST GPIO config failed");
    gpio_set_level(EXAMPLE_PIN_NUM_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(EXAMPLE_PIN_NUM_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));
#endif
#if EXAMPLE_TOUCH_RST >= 0
    /* ST7123 为 TDDI，CTP RST 需在 LCD 初始化前保持释放 */
    gpio_config_t tp_rst_gpio_config = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << EXAMPLE_TOUCH_RST,
    };
    ESP_GOTO_ON_ERROR(gpio_config(&tp_rst_gpio_config), err, TAG, "Touch RST GPIO config failed");
    gpio_set_level(EXAMPLE_TOUCH_RST, 1);
#endif

    // 创建ST7102控制面板
    esp_lcd_dpi_panel_config_t dpi_config = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 30,
        .virtual_channel = 0,
        .in_color_format = MIPI_DPI_PX_FORMAT,
        .out_color_format = MIPI_DPI_PX_FORMAT,
        .num_fbs = P4_LCD_PAGES,
        .video_timing =
            {
                .h_size = EXAMPLE_LCD_H_RES,
                .v_size = EXAMPLE_LCD_V_RES,
                .hsync_back_porch = 140,
                .hsync_pulse_width = 2,
                .hsync_front_porch = 120,
                .vsync_back_porch = 8,
                .vsync_pulse_width = 4,
                .vsync_front_porch = CONFIG_ASTER_P4_LCD_VFP,
            },

    };

    st7102_vendor_config_t vendor_config = {
        .init_cmds = lcd_init_cmds, // Uncomment these line if use custom initialization commands
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(st7102_lcd_init_cmd_t),
        .flags.use_mipi_interface = 1,
        .mipi_config =
            {
                .dsi_bus = mipi_dsi_bus,
                .dpi_config = &dpi_config,
            },
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = BSP_LCD_COLOR_DEPTH,
        .vendor_config = &vendor_config,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_st7102(io_handle, &panel_config, &lcd_panel), err, TAG,
                      "LCD init failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(lcd_panel), err, TAG, "LCD init failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(lcd_panel), err, TAG, "LCD init failed");
    /* Scanout is owned by the panel for its entire lifetime. Only refresh
     * notifications are needed; a borrowed draw buffer never enters a DMA queue. */
    const esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_refresh_done = lcd_refresh_done};
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(lcd_panel, &callbacks, NULL),
                      err, TAG, "LCD refresh callback failed");
    void *frame[3] = {NULL, NULL, NULL};
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(lcd_panel, P4_LCD_PAGES,
                                                         &frame[0], &frame[1], &frame[2]), err, TAG,
                      "LCD scanout missing");
    for (unsigned i = 0; i < P4_LCD_PAGES; ++i) {
        ESP_GOTO_ON_FALSE(frame[i], ESP_ERR_INVALID_STATE, err, TAG, "LCD scanout unavailable");
        display_pages.pages[i].data = frame[i];
    }
    scanout = frame[0];
    p4_lcd_damage(&display_pages, 0, EXAMPLE_LCD_V_RES);
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(lcd_panel, true), err, TAG, "LCD init failed");

    // 打开背光
    example_bsp_set_lcd_backlight(EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);

    return ret;

err:
    if (lcd_panel) {
        esp_lcd_panel_del(lcd_panel);
    }
    return ret;
}

static esp_err_t app_touch_init(void)
{
    /* TDDI：LCD 起来后先给触摸足够复位/就绪时间，避免驱动内仅等 10ms 就读版本失败 */
#if EXAMPLE_TOUCH_RST >= 0
    gpio_config_t tp_rst_gpio_config = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << EXAMPLE_TOUCH_RST,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&tp_rst_gpio_config), TAG, "Touch RST GPIO config failed");
    gpio_set_level(EXAMPLE_TOUCH_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(EXAMPLE_TOUCH_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
#endif

    i2c_master_bus_handle_t i2c_bus;
    ESP_RETURN_ON_ERROR(osptek_control_bus(&i2c_bus), TAG, "I2C bus init failed");

    esp_err_t probe = i2c_master_probe(i2c_bus, ESP_LCD_TOUCH_IO_I2C_ST7123_ADDRESS, 100);
    ESP_LOGI(TAG, "ST7123 I2C probe 0x%02X: %s", ESP_LCD_TOUCH_IO_I2C_ST7123_ADDRESS,
             esp_err_to_name(probe));
    if (probe != ESP_OK)
        return probe;

    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_ST7123_CONFIG();
    tp_io_config.scl_speed_hz = EXAMPLE_TOUCH_I2C_CLK_HZ;

    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c_bus, &tp_io_config, &tp_io_handle), TAG,
                        "Touch panel IO failed");

    /* RST 已在上方手动处理并加长等待，这里传 NC 避免驱动再次短复位 */
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = EXAMPLE_LCD_H_RES,
        .y_max = EXAMPLE_LCD_V_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = EXAMPLE_TOUCH_INT,
        .levels =
            {
                .reset = 0,
                .interrupt = 0,
            },
        .flags =
            {
                .swap_xy = 0,
                .mirror_x = 0,
                .mirror_y = 0,
            },
    };

    esp_err_t err = esp_lcd_touch_new_i2c_st7123(tp_io_handle, &tp_cfg, &touch_handle);
    if (err != ESP_OK) {
        esp_lcd_panel_io_del(tp_io_handle);
        return err;
    }
    touch_io = tp_io_handle;
    return ESP_OK;
}

/* The LCD never scans the LVGL canvas. Retire the previous scanout only
 * after the DPI driver has accepted a complete replacement. If scans stop,
 * keep the current frame, return to the UI loop, and retry on the next draw. */
static int present_ui(const uint8_t *canvas, uint32_t y, uint32_t height, bool last)
{
    p4_lcd_damage(&display_pages, y, height);
    ui_pending = true;
    if (!last)
        return 0;
    int slot = p4_lcd_writable(&display_pages, __atomic_load_n(&panel_scans, __ATOMIC_RELAXED));
    /* Two UI requests can arrive in one scan, e.g. a named screenshot or
     * the last frame of a gesture. Wait only if every page is protected.
     * Never take a page early, even if the refresh interrupt is lost. */
    if (slot < 0) {
        int64_t start = esp_timer_get_time();
        do {
            vTaskDelay(1);
            slot = p4_lcd_writable(&display_pages,
                                   __atomic_load_n(&panel_scans, __ATOMIC_RELAXED));
        } while (slot < 0 && esp_timer_get_time() - start < 40000);
    }
    if (slot < 0) {
        deferred_frames++;
        return -1;
    }
    p4_lcd_page_t *page = &display_pages.pages[slot];
    copied_bytes += p4_lcd_copy(page, canvas, EXAMPLE_LCD_H_RES * 2, EXAMPLE_LCD_V_RES);
    /* A panel-owned input triggers cache writeback and page selection.
     * There is no asynchronous copy hook or borrowed source in the driver. */
    if (esp_lcd_panel_draw_bitmap(lcd_panel, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES,
                                  page->data) != ESP_OK) {
        publish_errors++;
        return -1;
    }
    p4_lcd_published(&display_pages, slot, __atomic_load_n(&panel_scans, __ATOMIC_RELAXED));
    scanout = page->data;
    repaint_scanout = false;
    ui_pending = false;
    published_frames++;
    return 0;
}

/* Apps and decoders may free their pixels as soon as this call returns. */
static int present_pixels(const uint8_t *pixels, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t pitch)
{
    p4_lcd_damage(&display_pages, y, h);
    ui_pending = false;
    const size_t stride = EXAMPLE_LCD_H_RES * 2;
    uint8_t *first = scanout + y * stride;
    if (w == EXAMPLE_LCD_H_RES && pitch == w) {
        if (first != pixels)
            memcpy(first, pixels, h * stride);
    } else {
        for (uint32_t row = 0; row < h; row++)
            memcpy(first + row * stride + x * 2, pixels + (size_t)row * pitch * 2, w * 2);
    }
    /* A failed writeback leaves valid pixels in the CPU view. Retry the full
     * panel once, then carry the damage into the next present. This never
     * retains a caller pointer. Some board profiles have 128-byte lines. */
    const int flags = ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED;
    if (!repaint_scanout &&
        esp_cache_msync(first + x * 2, (h - 1) * stride + w * 2, flags) == ESP_OK)
        return 0;
    if (!repaint_scanout)
        copy_errors++;
    repaint_scanout = esp_cache_msync(scanout, EXAMPLE_LCD_V_RES * stride, flags) != ESP_OK;
    if (repaint_scanout)
        return -1;
    copy_recoveries++;
    return 0;
}

/* ST7123 protocol: five fixed 7-byte records at 0x0014..0x0036.
 * Keep their indices: the generic driver compacts valid points and loses IDs.
 * Read through the LAST supported record to acknowledge the controller frame. */
static int read_touch_frame(aster_idf_touch_point_t points[ASTER_IDF_MAX_TOUCH])
{
    if (gpio_get_level(EXAMPLE_TOUCH_INT)) {
        touch_idle++;
        return -1;
    }
    uint8_t report[4 + 7 * ASTER_IDF_MAX_TOUCH];
    touch_reads++;
    if (esp_lcd_panel_io_rx_param(touch_io, 0x0010, report, sizeof(report)) != ESP_OK) {
        touch_errors++;
        return -1;
    }
    if (!(report[0] & 0x08))
        return -1; /* No updated coordinates, retain last state. */
    int mask = 0;
    for (unsigned slot = 0; slot < ASTER_IDF_MAX_TOUCH; slot++) {
        const uint8_t *p = report + 4 + slot * 7;
        if (!(p[0] & 0x80))
            continue;
        points[slot].x = ((uint32_t)(p[0] & 0x3f) << 8) | p[1];
        points[slot].y = ((uint32_t)p[2] << 8) | p[3];
        mask |= 1u << slot;
    }
    return mask;
}

#if CONFIG_ASTER_P4_LCD_COLOR_BARS
static void lcd_color_bars(void)
{
    enum { ROWS = 8 };
    const uint16_t bars[] = {0xf800, 0x07e0, 0x001f, 0xffff, 0x0000, 0xffe0};
    uint16_t *pixels = heap_caps_malloc(EXAMPLE_LCD_H_RES * ROWS * sizeof(*pixels),
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels) {
        ESP_LOGW(TAG, "LCD test skipped: no scratch space");
        return;
    }
    for (unsigned y = 0; y < ROWS; y++)
        for (unsigned x = 0; x < EXAMPLE_LCD_H_RES; x++)
            pixels[y * EXAMPLE_LCD_H_RES + x] = bars[x * 6 / EXAMPLE_LCD_H_RES];
    for (unsigned y = 0; y < EXAMPLE_LCD_V_RES; y += ROWS) {
        unsigned left = EXAMPLE_LCD_V_RES - y;
        if (present_pixels((const uint8_t *)pixels, 0, y, EXAMPLE_LCD_H_RES,
                           left < ROWS ? left : ROWS, EXAMPLE_LCD_H_RES)) {
            ESP_LOGW(TAG, "LCD test interrupted");
            break;
        }
    }
    /* The delay is only for viewing. */
    heap_caps_free(pixels);
    vTaskDelay(pdMS_TO_TICKS(200));
}
#endif

void app_main(void)
{
#if CONFIG_ASTER_SYSTEM_OTA
    aster_idf_update_boot_begin();
#endif
#if CONFIG_ASTER_OSPTEK_USB_STORAGE
    osptek_usb_storage_register();
#endif
    aster_idf_power_register();
    aster_power_seal();
    aster_device_seal();
    aster_os_seal();
    aster_services_seal();
    aster_network_seal();
    /* P4 has no local RF entropy source: C5 Wi-Fi is a different chip.
     * This board profile reserves P4's SAR ADC for hardware RNG entropy;
     * microphone capture uses the external ES8311 over I2S. */
    bootloader_random_enable();
    ESP_ERROR_CHECK(app_lcd_init());
#if CONFIG_ASTER_P4_LCD_COLOR_BARS
    lcd_color_bars();
#endif
    esp_err_t ret = app_touch_init();
    if (ret != ESP_OK)
        ESP_LOGW(TAG, "Touch unavailable: %s; display remains available", esp_err_to_name(ret));
    static const aster_system_info_t identity = {
        .platform = "esp-idf",
        .board = CONFIG_ASTER_BOARD_ID,
        .soc = "esp32p4",
        .cpu_arch = ASTER_ARCH_RISCV,
        .cpu_freq_hz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 1000000,
        .cpu_count = 2,
        .ram_internal = 768 * 1024,
        .ram_external = 32 * 1024 * 1024,
        .flash_size = 16 * 1024 * 1024,
    };
    aster_idf_io_t io = {
        .width = CONFIG_ASTER_DISPLAY_WIDTH,
        .height = CONFIG_ASTER_DISPLAY_HEIGHT,
        .present = present_pixels,
        .present_ui = present_ui,
        .system_info = &identity,
        .backlight = osptek_backlight,
        .touch_frame = ret == ESP_OK ? read_touch_frame : NULL,
        .max_touch_points = ASTER_IDF_MAX_TOUCH,
        .display_perf_reset = display_perf_reset,
        .display_perf_report = display_perf_report,
    };
    /* The runtime owns touch reads; do not poll the controller from app_main. */
    aster_idf_set_io(&io);
    aster_idf_set_capture(capture_scanout);
    ESP_LOGI(TAG, "Aster RGB565 display ready; touch=%s",
             io.touch_frame ? "ready (5 points)" : "unavailable");
    osptek_storage_start();
    int audio = aster_idf_audio_start();
    if (audio)
        ESP_LOGW(TAG, "Audio unavailable: %d", audio);
#ifdef ASTER_IDF_MEDIA_PLAYER
    if (!audio) {
        int media = aster_idf_player_register();
        if (media)
            ESP_LOGW(TAG, "Media player unavailable: %d", media);
    }
#endif
    aster_audio_output_seal();
    int apps = aster_idf_apps_start();
    if (apps)
        ESP_LOGE(TAG, "Application worker unavailable: %d", apps);
    aster_idf_set_app_command(aster_idf_apps_command);
    /* Touch reset (GPIO6, shared with C5 boot) must precede Hosted startup.
     * Hosted controls the companion reset through GPIO54. */
    int network = aster_idf_network_start();
    if (network)
        ESP_LOGW(TAG, "Network or console startup failed: %d", network);
    int transfer = aster_idf_transfer_register();
    if (transfer)
        ESP_LOGW(TAG, "Serial package transfer unavailable: %d", transfer);
#if CONFIG_ASTER_SYSTEM_OTA
    const aster_idf_update_guard_t guard = {
        .apps_busy = aster_idf_apps_busy,
        .files_lock = aster_app_mgr_files_lock,
        .files_unlock = aster_app_mgr_files_unlock,
    };
    int updater = aster_idf_update_register(&guard);
    if (updater)
        ESP_LOGE(TAG, "System updater unavailable: %d", updater);
    aster_idf_update_boot_check(!apps && !audio && !network && !transfer && !updater && io.touch_frame &&
                                scanout && __atomic_load_n(&panel_scans, __ATOMIC_RELAXED));
#endif
}
