cmake_minimum_required(VERSION 3.20.0)

get_filename_component(KFSW_WORKSPACE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms/third_party/libcsp"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services"
)

# Only the loopback test uses this public fixture. Never use the operator's key.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/param-auth.fixture" "public native_sim fixture")
set(CONFIG_KFSW_CSP_HMAC_KEY_FILE "\"${CMAKE_CURRENT_BINARY_DIR}/param-auth.fixture\""
    CACHE STRING "" FORCE)
set(CSP_USE_RDP OFF CACHE BOOL "" FORCE)
set(CSP_USE_PROMISC OFF CACHE BOOL "" FORCE)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_services_param_auth_tests LANGUAGES C)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE
    "${KFSW_WORKSPACE_ROOT}/kfsw-services/third_party/libparam/include")
target_link_libraries(app PRIVATE kfsw::services kfsw::comms kfsw_libparam)
