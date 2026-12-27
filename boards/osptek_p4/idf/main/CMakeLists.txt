idf_component_register(SRCS "main.c" "storage.c" "../port/control_bus.c" INCLUDE_DIRS "." PRIV_INCLUDE_DIRS "../port" REQUIRES aster_apps aster_transfer aster_connectivity aster_update esp_lcd_st7102 esp_lcd_touch_st7123 esp_driver_i2c esp_driver_gpio esp_driver_ledc esp_hw_support esp_psram esp_mm aster_runtime fatfs sdmmc esp_driver_sdmmc bootloader_support)
if(CONFIG_ASTER_OSPTEK_USB_STORAGE)
    include("../../../../systems/espidf/adapters/usb_sdmmc/adapter.cmake")
endif()
