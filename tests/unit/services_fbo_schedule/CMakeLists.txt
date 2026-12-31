cmake_minimum_required(VERSION 3.20.0)

get_filename_component(KFSW_WORKSPACE_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../../.."
    ABSOLUTE
)

list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms/third_party/libcsp"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services"
)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_services_fbo_schedule_tests LANGUAGES C)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE "${KFSW_WORKSPACE_ROOT}/kfsw-services/src/fbo")
target_link_libraries(app PRIVATE kfsw::services)
if(CONFIG_KFSW_COMMAND_CSP)
    target_link_libraries(app PRIVATE kfsw::comms)
    zephyr_link_libraries(-Wl,--wrap=kfsw_csp_get_info -Wl,--wrap=csp_connect)
endif()

zephyr_link_libraries(-Wl,--wrap=kfsw_fbo_schedule_clock_seconds
    -Wl,--wrap=kfsw_command_is_initialized
    -Wl,--wrap=kfsw_time_monotonic_ms
    -Wl,--wrap=z_impl_k_sem_take
    -Wl,--wrap=z_impl_k_mutex_lock -Wl,--wrap=z_impl_k_mutex_unlock -Wl,--wrap=crc32_ieee_update)
