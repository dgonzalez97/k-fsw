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
project(kfsw_app_param_tables_tests LANGUAGES C)

# Tests the application's own tables, not copies.
target_sources(app PRIVATE
    src/main.c
    ../../../app/src/parameters/board_table.c
    ../../../app/src/parameters/system_table.c
    ../../../app/src/parameters/telemetry_table.c
    ../../../app/src/parameters/csp_table.c
    ../../../app/src/parameters/storage_table.c
    ../../../app/src/parameters/watchdog_table.c
)
# This build has no UART. The CSP table counts the links that main.c presents.
set_source_files_properties(../../../app/src/parameters/csp_table.c
    PROPERTIES COMPILE_DEFINITIONS CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT=1)
target_include_directories(app PRIVATE
    ../../../app/src
)
zephyr_include_directories(../../../app/include)
target_link_libraries(app PRIVATE kfsw::services kfsw::comms)
# Stands in for a link that did not open.
zephyr_link_libraries(-Wl,--wrap=kfsw_csp_route_table_apply)
