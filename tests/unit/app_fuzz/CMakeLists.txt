cmake_minimum_required(VERSION 3.20.0)

get_filename_component(KFSW_WORKSPACE_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../../.."
    ABSOLUTE
)
set(KFSW_APP "${CMAKE_CURRENT_LIST_DIR}/../../../app")

list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms/third_party/libcsp"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services"
)

# The hosted application's own configuration, then what the test changes.
set(CONF_FILE
    "${KFSW_APP}/prj.conf"
    "${KFSW_APP}/boards/native_sim_native_64.conf"
    "${CMAKE_CURRENT_LIST_DIR}/prj.conf"
)
set(DTC_OVERLAY_FILE "${KFSW_APP}/boards/native_sim_native_64.overlay")
set(CSP_USE_RDP ON CACHE BOOL "" FORCE)
set(CSP_USE_PROMISC OFF CACHE BOOL "" FORCE)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_app_fuzz_tests LANGUAGES C)

target_sources(app PRIVATE
    src/main.c
    src/files.c
    src/packets.c
    "${KFSW_APP}/src/main.c"
    "${KFSW_APP}/src/startup_monitors.c"
    "${KFSW_APP}/src/startup_network.c"
    "${KFSW_APP}/src/clock_host.c"
    "${KFSW_APP}/src/hk_entries.c"
    "${KFSW_APP}/src/commands/command_definitions.c"
    "${KFSW_APP}/src/remexec/remexec_allowlist.c"
    "${KFSW_APP}/src/parameters/board_table.c"
    "${KFSW_APP}/src/parameters/csp_table.c"
    "${KFSW_APP}/src/parameters/storage_table.c"
    "${KFSW_APP}/src/parameters/system_table.c"
    "${KFSW_APP}/src/parameters/telemetry_table.c"
)
# The test starts the application's entry point in a thread of its own.
set_source_files_properties("${KFSW_APP}/src/main.c" PROPERTIES
    COMPILE_DEFINITIONS "main=kfsw_app_main"
)
target_include_directories(app PRIVATE
    "${KFSW_APP}/src"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services/src"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services/third_party/libparam/include"
)
zephyr_include_directories("${KFSW_APP}/include")
target_link_libraries(app PRIVATE kfsw::platform kfsw::services kfsw::comms kfsw_libparam)
# A reset would end the run, so the test counts it instead.
zephyr_link_libraries(-Wl,--wrap=sys_reboot)
