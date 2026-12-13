cmake_minimum_required(VERSION 3.20.0)

get_filename_component(KFSW_WORKSPACE_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../../.."
    ABSOLUTE
)

list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services"
)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_services_boot_tests LANGUAGES C)

if(INJECTED_BOOT)
    target_sources(app PRIVATE src/injected.c)
    zephyr_link_libraries(-Wl,--wrap=kfsw_lastwords_take
        -Wl,--wrap=kfsw_platform_get_reset_cause
        -Wl,--wrap=kfsw_platform_reset_cause_is_watchdog
        -Wl,--wrap=kfsw_platform_get_hardware_id)
else()
    target_sources(app PRIVATE src/main.c)
endif()
target_include_directories(app PRIVATE
    ../../support/include
)
target_link_libraries(app PRIVATE kfsw::services)
