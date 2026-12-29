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
zephyr_link_libraries(
    -Wl,--wrap=kfsw_time_monotonic_ms
    -Wl,--wrap=sys_reboot
    -Wl,--wrap=nvs_write
    -Wl,--wrap=k_work_cancel_delayable_sync
    -Wl,--wrap=k_work_reschedule
    -Wl,--wrap=kfsw_log_write_evidence
    -Wl,--wrap=kfsw_event_emit
)
project(kfsw_services_gndwdt_tests LANGUAGES C)

target_sources(app PRIVATE src/main.c)
target_link_libraries(app PRIVATE kfsw::services)

if(RESET_ONLY)
    target_compile_definitions(app PRIVATE RESET_ONLY=1)
endif()
