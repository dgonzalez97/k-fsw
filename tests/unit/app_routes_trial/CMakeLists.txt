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
project(kfsw_app_routes_trial_tests LANGUAGES C)

# main.c includes csp_table.c, to start it again with its state cleared.
target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE ../../../app/src ../../../app/src/parameters)
target_link_libraries(app PRIVATE kfsw::services kfsw::comms)
zephyr_link_libraries(-Wl,--wrap=kfsw_csp_route_table_apply -Wl,--wrap=kfsw_param_set_volatile
    -Wl,--wrap=kfsw_csp_get_info)
# The boot store and the parameter file are stand-ins.
target_compile_definitions(app PRIVATE CONFIG_KFSW_BOOT_STORE=1 CONFIG_KFSW_PARAM_PERSISTENCE=1)
if(TEST_GOLDEN)
    target_compile_definitions(app PRIVATE CONFIG_KFSW_GOLDEN_IMAGE=1)
endif()
