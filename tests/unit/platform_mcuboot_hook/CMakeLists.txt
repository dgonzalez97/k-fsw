cmake_minimum_required(VERSION 3.20.0)
get_filename_component(KFSW_WORKSPACE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES "${KFSW_WORKSPACE_ROOT}/kfsw-platform")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_platform_mcuboot_hook_tests LANGUAGES C)
target_sources(app PRIVATE src/main.c
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform/src/mcuboot_hook.c"
    "${ZEPHYR_MCUBOOT_MODULE_DIR}/boot/bootutil/src/fault_injection_hardening.c")
target_include_directories(app PRIVATE "${ZEPHYR_MCUBOOT_MODULE_DIR}/boot/bootutil/src")
# Compile the production hook against pinned bootutil types with controlled bootutil results.
target_compile_definitions(app PRIVATE CONFIG_BOOT_FIH_PROFILE_OFF=1 CONFIG_BOOT_GO_HOOKS=1)
if(KFSW_TEST_FIRMWARE_LOADER)
    target_compile_definitions(app PRIVATE CONFIG_BOOT_FIRMWARE_LOADER=1)
else()
    target_compile_definitions(app PRIVATE CONFIG_BOOT_SWAP_USING_OFFSET=1)
endif()
target_link_libraries(app PRIVATE kfsw::platform MCUBOOT_BOOTUTIL)
zephyr_link_libraries(-Wl,--wrap=boot_read_swap_state_by_id)
