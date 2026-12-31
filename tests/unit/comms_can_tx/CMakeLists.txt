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
project(kfsw_comms_can_tx_tests LANGUAGES C)

target_sources(app PRIVATE ../../../app/src/parameters/board_table.c)
target_include_directories(app PRIVATE ../../../app/src)
target_link_libraries(app PRIVATE kfsw::comms kfsw::services)
if(CAN_LIFECYCLE)
    target_sources(app PRIVATE src/lifecycle.c ../../../app/src/parameters/csp_table.c)
    zephyr_link_libraries(-Wl,--wrap=k_free -Wl,--wrap=z_impl_can_set_bitrate)
else()
    target_sources(app PRIVATE src/main.c)
    zephyr_link_libraries(-Wl,--wrap=z_impl_k_thread_join -Wl,--wrap=k_free -Wl,--wrap=kfsw_csp_ping)
endif()
