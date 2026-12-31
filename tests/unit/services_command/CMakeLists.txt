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
project(kfsw_services_command_tests LANGUAGES C)

if(COMMAND_REGISTRY_TEST)
    target_sources(app PRIVATE src/registry.c)
    target_compile_options(kfsw_services PRIVATE -fno-builtin-memchr)
    zephyr_link_libraries(-Wl,--wrap=memchr)
else()
    target_sources(app PRIVATE src/main.c)
endif()
target_link_libraries(app PRIVATE kfsw::services)
