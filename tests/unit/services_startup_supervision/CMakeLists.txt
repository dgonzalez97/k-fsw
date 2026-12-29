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
project(kfsw_startup_supervision_tests LANGUAGES C)

target_sources(app PRIVATE src/main.c)
target_link_libraries(app PRIVATE kfsw::services)

# Each scenario is its own image: supervision phases never walk back.
if(NOT DEFINED SCENARIO)
    set(SCENARIO 1)
endif()
target_compile_definitions(app PRIVATE SCENARIO=${SCENARIO})
if(SCENARIO EQUAL 5 OR SCENARIO EQUAL 14)
    zephyr_link_libraries(-Wl,--wrap=kfsw_platform_watchdog_release)
endif()

if(SCENARIO EQUAL 11 OR SCENARIO EQUAL 12 OR SCENARIO EQUAL 14)
    zephyr_link_libraries(-Wl,--wrap=k_work_schedule)
endif()

if(SCENARIO EQUAL 14)
    zephyr_link_libraries(-Wl,--wrap=kfsw_time_monotonic_ms)
endif()
