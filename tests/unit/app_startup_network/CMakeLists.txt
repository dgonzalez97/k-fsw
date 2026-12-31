cmake_minimum_required(VERSION 3.20.0)
get_filename_component(workspace "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES "${workspace}/kfsw-platform" "${workspace}/kfsw-services")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_app_startup_network_tests LANGUAGES C)

set(app_src "${workspace}/k-fsw/app/src")
target_sources(app PRIVATE src/main.c "${app_src}/startup_network.c")
target_include_directories(app PRIVATE
    "${app_src}"
    "${workspace}/kfsw-comms/include"
    "${workspace}/kfsw-services/include")
# Exercise production wiring with stubs instead of starting real servers.
target_compile_definitions(app PRIVATE
    CONFIG_KFSW_CSP=1 CONFIG_KFSW_CSP_ADDRESS=1
    CONFIG_KFSW_PARAM_CSP=1 CONFIG_KFSW_PARAM_PORT=10
    CONFIG_KFSW_COMMAND_CSP=1 CONFIG_KFSW_COMMAND_CSP_PORT=11)
if(TEST_STARTUP_CAN)
    target_compile_definitions(app PRIVATE CONFIG_KFSW_CSP_CAN=1)
endif()
