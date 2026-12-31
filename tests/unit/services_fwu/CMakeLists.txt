cmake_minimum_required(VERSION 3.20.0)

get_filename_component(KFSW_WORKSPACE_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../../.."
    ABSOLUTE
)

list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services"
)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_services_fwu_tests LANGUAGES C)

if(CONFIG_MCUBOOT_IMG_MANAGER)
    # Exercise the FWU handshake with the real trailer library on native_sim,
    # without building the test executable as a bootloader payload.
    target_compile_definitions(kfsw_services PRIVATE CONFIG_KFSW_FWU_MCUBOOT=1)
    target_link_libraries(kfsw_services PRIVATE MCUBOOT_BOOTUTIL)
    target_link_libraries(app PRIVATE MCUBOOT_BOOTUTIL)
    target_sources(app PRIVATE src/mcuboot.c)
    zephyr_link_libraries(-Wl,--wrap=mcuboot_swap_type)
else()
    target_sources(app PRIVATE src/main.c)
endif()
target_link_libraries(app PRIVATE kfsw::services)
zephyr_link_libraries(-Wl,--wrap=flash_area_flatten -Wl,--wrap=flash_area_read)
