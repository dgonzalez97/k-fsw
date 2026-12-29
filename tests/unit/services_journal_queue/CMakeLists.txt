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

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_services_journal_queue_tests LANGUAGES C)

target_sources(app PRIVATE src/main.c)
target_link_libraries(app PRIVATE kfsw::services)

target_include_directories(app PRIVATE "${KFSW_WORKSPACE_ROOT}/kfsw-services/src/journal")
zephyr_link_libraries(-Wl,--wrap=fs_write -Wl,--wrap=fs_sync -Wl,--wrap=kfsw_storage_is_ready)

if(CONFIG_KFSW_LOG_REMOTE)
  target_sources(app PRIVATE src/remote.c)
  target_link_libraries(app PRIVATE kfsw::comms)
  zephyr_link_libraries(-Wl,--wrap=csp_send)
endif()
