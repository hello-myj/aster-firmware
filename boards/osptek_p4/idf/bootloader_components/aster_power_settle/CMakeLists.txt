# SPDX-License-Identifier: MIT
# This board needs time for the DCDC feedback path to settle before the HP
# regulator is released. Change only the existing rev >= 3.1 branch of the
# second-stage loader. Neither the application nor the IDF checkout is edited.
idf_component_register(PRIV_REQUIRES esp_hw_support)
if(NOT BOOTLOADER_BUILD OR NOT CONFIG_IDF_TARGET_ESP32P4 OR
   CONFIG_ESP32P4_SELECTS_REV_LESS_V3 OR CONFIG_ESP32P4_REV_MIN_FULL LESS 300)
    return()
endif()

idf_component_get_property(hw esp_hw_support COMPONENT_LIB)
idf_component_get_property(base esp_hw_support COMPONENT_DIR)
set(init "${base}/port/esp32p4/rtc_clk_init.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${init}")
file(READ "${init}" code)
set(anchor "CLEAR_PERI_REG_MASK(PMU_DCM_CTRL_REG, PMU_DCDC_FB_RES_FORCE_PD);")
string(FIND "${code}" "${anchor}" begin)
string(FIND "${code}" "${anchor}" last REVERSE)
if(begin LESS 0 OR NOT begin EQUAL last)
    message(FATAL_ERROR "P4C5: missing or ambiguous DCDC handoff, review boot timing")
endif()
# Match the precise rev >= 3.1 handoff, including both surrounding operations.
# An upstream change to this sequence needs review before the workaround applies.
string(CONCAT pattern
    "esp_rom_delay_us\\(1000\\);[ \t\r\n]+"
    "#if CONFIG_ESP32P4_REV_MIN_FULL >= 300[ \t\r\n]+"
    "if \\(ESP_CHIP_REV_ABOVE\\(chip_version, 301\\)\\) \\{[ \t\r\n]+"
    "REG_SET_FIELD\\(LP_SYSTEM_REG_SYS_CTRL_REG, LP_SYSTEM_REG_LP_FIB_SEL, 0xEF\\);[ \t]*(//[^\r\n]*)?[\r\n]+[ \t]*"
    "CLEAR_PERI_REG_MASK\\(PMU_DCM_CTRL_REG, PMU_DCDC_FB_RES_FORCE_PD\\);[ \t\r\n]+"
    "esp_rom_delay_us\\(([1-9][0-9]*)\\);[ \t\r\n]+\\}[ \t\r\n]+#endif[ \t\r\n]+"
    "pmu_ll_hp_set_regulator_xpd\\(&PMU, PMU_MODE_HP_ACTIVE, false\\);")
string(REGEX MATCH "${pattern}" call "${code}")
if(NOT call)
    message(FATAL_ERROR "P4C5: ESP-IDF DCDC handoff changed, review boot timing")
endif()
set(delay "${CMAKE_MATCH_2}")
if(delay GREATER_EQUAL 30)
    return()
endif()
if(NOT delay EQUAL 10)
    message(FATAL_ERROR "P4C5: unexpected ESP-IDF feedback delay")
endif()

string(REGEX REPLACE "esp_rom_delay_us\\(10\\);([ \t\r\n]+\\})" "esp_rom_delay_us(30);\\1" adjusted "${call}")
string(REPLACE "${call}" "${adjusted}" staged "${code}")
set(local "${CMAKE_CURRENT_BINARY_DIR}/rtc_clk_init.c")
file(CONFIGURE OUTPUT "${local}" CONTENT "${staged}" @ONLY)
file(READ "${local}" generated)
if(NOT generated STREQUAL staged)
    message(FATAL_ERROR "P4C5: unintended substitutions in bootloader clock source")
endif()
get_target_property(sources ${hw} SOURCES)
list(FIND sources "${init}" index)
if(index LESS 0)
    message(FATAL_ERROR "P4C5: esp_hw_support no longer builds the expected clock source")
endif()
list(REMOVE_AT sources ${index})
list(INSERT sources ${index} "${local}")
set_property(TARGET ${hw} PROPERTY SOURCES "${sources}")
message(STATUS "P4C5 bootloader: DCDC feedback settling time 30 us")
