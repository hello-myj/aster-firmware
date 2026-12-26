set(update_core "${CMAKE_CURRENT_LIST_DIR}/../../../../common/update")
idf_component_register(SRCS "update.c" INCLUDE_DIRS "." PRIV_REQUIRES app_update bootloader_support
    console esp_http_client mbedtls esp_partition esp_timer)
if(CONFIG_ASTER_SYSTEM_OTA)
    # Keep the descriptor after esp_app_desc_t even with section garbage collection.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u aster_update_descriptor")
    target_sources(${COMPONENT_LIB} PRIVATE "${update_core}/update.c")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${update_core}" "${update_core}/../port")
endif()
