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

# Reuse the existing persistence fixture without defining another flash layout.
set(DTC_OVERLAY_FILE
    "${CMAKE_CURRENT_LIST_DIR}/../services_param_persistence/boards/native_sim_native_64.overlay"
    "${CMAKE_CURRENT_LIST_DIR}/app.overlay"
)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_services_boot_diagnostics_tests LANGUAGES C)

target_sources(app PRIVATE
    src/main.c
)
target_include_directories(app PRIVATE
    ../../support/include
)
target_link_libraries(app PRIVATE kfsw::services)

if(CONFIRMATION_TEST)
    target_compile_definitions(app PRIVATE CONFIRMATION_TEST=1)
    target_compile_definitions(kfsw_services PRIVATE
        CONFIG_BOOTLOADER_MCUBOOT=1 CONFIG_MCUBOOT_IMG_MANAGER=1)
    target_link_libraries(kfsw_services PRIVATE MCUBOOT_BOOTUTIL)
    target_link_libraries(app PRIVATE MCUBOOT_BOOTUTIL)
    zephyr_link_libraries(-Wl,--wrap=fs_open -Wl,--wrap=fs_read -Wl,--wrap=fs_close
        -Wl,--wrap=flash_area_open -Wl,--wrap=flash_area_read)
endif()
