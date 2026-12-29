cmake_minimum_required(VERSION 3.20.0)

get_filename_component(KFSW_WORKSPACE_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../../.."
    ABSOLUTE
)

list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services"
)

if(KFSW_TEST_CAN_AUTHORITY)
    list(APPEND EXTRA_CONF_FILE "${CMAKE_CURRENT_LIST_DIR}/../../hil/fwu/can-authority.conf")
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(kfsw_authority_policy_tests LANGUAGES C)

target_sources(app PRIVATE src/main.c)
if(KFSW_TEST_CAN_AUTHORITY)
    target_compile_definitions(app PRIVATE KFSW_TEST_CAN_AUTHORITY=1)
endif()
target_link_libraries(app PRIVATE kfsw::services)
