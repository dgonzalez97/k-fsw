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

set(CSP_REPRODUCIBLE_BUILDS ON CACHE BOOL "" FORCE)
set(CSP_USE_RDP OFF CACHE BOOL "" FORCE)
set(CSP_USE_HMAC OFF CACHE BOOL "" FORCE)
set(CSP_USE_PROMISC OFF CACHE BOOL "" FORCE)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_app_csp_buffers_tests LANGUAGES C)

# The real router, the real probe and the real health service.
target_sources(app PRIVATE src/main.c ../../../app/src/csp_liveness.c)
target_include_directories(app PRIVATE ../../../app/src)
target_link_libraries(app PRIVATE kfsw::services kfsw::comms)
zephyr_link_libraries(-Wl,--wrap=kfsw_platform_watchdog_release
                     -Wl,--wrap=kfsw_platform_watchdog_feed)
