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

set(CSP_USE_RDP ON CACHE BOOL "" FORCE)
set(CSP_REPRODUCIBLE_BUILDS ON CACHE BOOL "" FORCE)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_command_health_tests LANGUAGES C)

target_sources(app PRIVATE src/main.c)
target_link_libraries(app PRIVATE kfsw::services kfsw::comms)

target_include_directories(app PRIVATE "${KFSW_WORKSPACE_ROOT}/kfsw-services/src/command")
zephyr_link_libraries(
    -Wl,--wrap=csp_accept -Wl,--wrap=csp_close -Wl,--wrap=csp_conn_src
    -Wl,--wrap=csp_send -Wl,--wrap=csp_read
    -Wl,--wrap=csp_buffer_get -Wl,--wrap=csp_buffer_free
    -Wl,--wrap=csp_listen -Wl,--wrap=csp_bind
    -Wl,--wrap=kfsw_platform_watchdog_release
    -Wl,--wrap=kfsw_platform_watchdog_feed
    -Wl,--wrap=kfsw_csp_get_info -Wl,--wrap=kfsw_csp_packet_ingress
)
