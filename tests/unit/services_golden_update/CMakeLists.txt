cmake_minimum_required(VERSION 3.20.0)
get_filename_component(KFSW_WORKSPACE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES "${KFSW_WORKSPACE_ROOT}/kfsw-platform" "${KFSW_WORKSPACE_ROOT}/kfsw-services")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_services_golden_update_tests LANGUAGES C)
execute_process(COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/fixture.py
    ${ZEPHYR_MCUBOOT_MODULE_DIR}/root-ec-p256.pem ${CMAKE_CURRENT_BINARY_DIR}/fixture.h
    RESULT_VARIABLE fixture_result)
if(NOT fixture_result EQUAL 0)
    message(FATAL_ERROR "Cannot sign Golden test fixtures")
endif()
target_include_directories(app PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_sources(app PRIVATE src/main.c)
target_link_libraries(app PRIVATE kfsw::services)
# Use MCUboot trailer reads on native flash, with controlled active-slot flags.
target_compile_definitions(kfsw_services PRIVATE CONFIG_KFSW_FWU_MCUBOOT=1)
target_link_libraries(kfsw_services PRIVATE MCUBOOT_BOOTUTIL)
zephyr_link_libraries(-Wl,--wrap=flash_area_flatten -Wl,--wrap=flash_area_write
    -Wl,--wrap=flash_area_read -Wl,--wrap=boot_is_img_confirmed -Wl,--wrap=mcuboot_swap_type)
