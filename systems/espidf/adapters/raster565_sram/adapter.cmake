# SPDX-License-Identifier: MIT
target_sources(${COMPONENT_LIB} PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/port.c"
    "${ASTER_COMMON_ROOT}/graphics/aster_raster565.cpp")
target_include_directories(${COMPONENT_LIB} PRIVATE "${ASTER_COMMON_ROOT}/graphics")
set_source_files_properties("${ASTER_COMMON_ROOT}/graphics/aster_raster565.cpp"
    PROPERTIES COMPILE_OPTIONS "-O3")
if(ASTER_BOARD_RASTER_PAIRS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ASTER_BOARD_RASTER_PAIRS=1)
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::pthread)
endif()
