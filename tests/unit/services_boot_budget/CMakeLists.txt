cmake_minimum_required(VERSION 3.20.0)
get_filename_component(KFSW_WORKSPACE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_services_boot_budget_tests LANGUAGES C)
if(BOOT_BUDGET_COLD)
    target_sources(app PRIVATE src/cold.c)
    target_compile_definitions(app PRIVATE COLD_${BOOT_BUDGET_COLD}=1)
    zephyr_link_libraries(-Wl,--wrap=kfsw_boot_store_open -Wl,--wrap=kfsw_boot_store_read)
else()
    target_sources(app PRIVATE src/main.c)
    zephyr_link_libraries(-Wl,--wrap=nvs_write -Wl,--wrap=kfsw_health_get_status
        -Wl,--wrap=k_work_schedule)
endif()
target_link_libraries(app PRIVATE kfsw::services MCUBOOT_BOOTUTIL)

if(BOOT_BUDGET_BASELINE)
    target_compile_definitions(app PRIVATE BOOT_BUDGET_BASELINE=1)
endif()

if(BOOT_BUDGET_UNHEALTHY)
    target_compile_definitions(app PRIVATE BOOT_BUDGET_UNHEALTHY=1)
endif()
if(BOOT_BUDGET_RECOVERY)
    target_compile_definitions(app PRIVATE BOOT_BUDGET_RECOVERY=1)
endif()
