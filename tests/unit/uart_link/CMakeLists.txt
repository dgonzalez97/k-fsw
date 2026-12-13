cmake_minimum_required(VERSION 3.20.0)

get_filename_component(KFSW_WORKSPACE_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../../.."
    ABSOLUTE
)

list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms/third_party/libcsp"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms"
)

set(CSP_REPRODUCIBLE_BUILDS ON CACHE BOOL "" FORCE)
set(CSP_USE_RDP OFF CACHE BOOL "" FORCE)
set(CSP_USE_HMAC OFF CACHE BOOL "" FORCE)
set(CSP_USE_PROMISC OFF CACHE BOOL "" FORCE)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_uart_link_tests LANGUAGES C)

if(CONFIG_KFSW_CSP_UART_LINK_TEST)
  target_sources(app PRIVATE src/main.c src/glue.c)
else()
  target_sources(app PRIVATE src/disabled.c)
endif()
target_link_libraries(app PRIVATE kfsw::comms)
target_include_directories(app PRIVATE "${KFSW_WORKSPACE_ROOT}/kfsw-comms/src")
