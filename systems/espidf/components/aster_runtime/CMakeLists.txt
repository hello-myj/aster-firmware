include(${CMAKE_CURRENT_LIST_DIR}/../../../../common/sources.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../../../common/setup/service.cmake)
idf_component_register(
    SRCS
    ${ASTER_COMMON_PACKAGE_SOURCES}
    ${ASTER_COMMON_TOUCH_CAL}
    "runtime.c"
    "${ASTER_COMMON_ROOT}/port/aster_cli.c"
    "aot_profile.c"
    "graphics.c"
    "files.c"
    "timers.c"
    "apps.c"
    "wifi.c"
    "clock.c"
    "network.c"
    "audio.c"
    "images.c"
    "devices.c"
    "../../../zephyr/services/aster_pkg.c"
    "../../../zephyr/services/aster_app_mgr.c"
    "../../../zephyr/services/aster_versions.c"
    "../../../zephyr/services/aster_storage.c"
    "../../../zephyr/services/aster_sig.c"
    "../../../zephyr/services/aster_kv.c"
    INCLUDE_DIRS
    ${ASTER_COMMON_INCLUDE_DIRS}
    "."
    "../../../../contract/include"
    REQUIRES
    aster_render
    aster_connectivity
    aster_transport
    aster_audio
    wamr
    esp_timer
    heap
    freertos)

idf_component_get_property(ASTER_WAMR_LIB wamr COMPONENT_LIB)
target_include_directories(${ASTER_WAMR_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../port")
if(CONFIG_IDF_TARGET_ESP32P4 OR CONFIG_IDF_TARGET_ESP32S31)
    # Compile AOT admission and native calls against the actual WAMR configuration.
    target_sources(${ASTER_WAMR_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../port/service_invoke.c")
endif()
if(CONFIG_IDF_TARGET_ESP32P4)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=wasm_runtime_invoke_native")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ASTER_IDF_DIRECT_GATES=1)
endif()
target_sources(${COMPONENT_LIB} PRIVATE ${ASTER_SETUP_SERVICE_SOURCES})
if(CONFIG_ASTER_APP_PROFILE)
    target_sources(${COMPONENT_LIB} PRIVATE app_profile.c)
endif()
if(CONFIG_ASTER_P4_BENCHMARK_ROWS)
    target_sources(${COMPONENT_LIB} PRIVATE "bench_rows.c" "bench_bsp.c" "bench_bsp_geom.cpp")
    set_source_files_properties("bench_bsp.c" "bench_bsp_geom.cpp" PROPERTIES COMPILE_OPTIONS "-O3")
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::pthread)
endif()
add_dependencies(${COMPONENT_LIB} aster_setup_page)
target_compile_definitions(
    ${COMPONENT_LIB} PRIVATE WASM_ENABLE_THREAD_MGR=1 ASTER_SYSTEM_ESP_IDF=1
                             "CONFIG_ASTER_TARGET_ID=\"riscv\"" CONFIG_ASTER_AOT_TARGET_ID=2)
if(CONFIG_IDF_TARGET_ESP32P4 OR CONFIG_IDF_TARGET_ESP32S31)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ASTER_REQUIRE_AOT=1)
endif()
if(CONFIG_ASTER_BOARD_OSPTEK_P4)
    # Publish the transport switch to both console components. The shared
    # package header must remain independent of ESP-IDF and sdkconfig.h.
    target_compile_definitions(${COMPONENT_LIB} PUBLIC ASTER_SERIAL_REUSE=1)
endif()
if(CONFIG_WAMR_ENABLE_AOT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_ASTER_AOT=1)
endif()
