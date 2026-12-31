cmake_minimum_required(VERSION 3.20.0)
get_filename_component(KFSW_WORKSPACE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services")
set(DTC_OVERLAY_FILE "${CMAKE_CURRENT_LIST_DIR}/../services_param_persistence/boards/native_sim_native_64.overlay")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_app_startup_tests LANGUAGES C)
target_sources(app PRIVATE
    src/main.c
    "${KFSW_WORKSPACE_ROOT}/k-fsw/app/src/startup_monitors.c")
target_include_directories(app PRIVATE
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform/include"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services/include")
# Compile the production entry point with service stubs, including MCUboot-only calls.
target_compile_definitions(app PRIVATE SCENARIO=${SCENARIO})
