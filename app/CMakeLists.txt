cmake_minimum_required(VERSION 3.20.0)

# This repository, and the workspace it was fetched into. The workspace is
# found by its west directory rather than assumed to be two levels up, so a git
# worktree of this repository builds its own sources against the one workspace
# that holds Zephyr and the dependency modules.
get_filename_component(KFSW_REPO_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/.."
    ABSOLUTE
)
set(KFSW_WORKSPACE_ROOT "${KFSW_REPO_ROOT}")
while(NOT EXISTS "${KFSW_WORKSPACE_ROOT}/.west")
    get_filename_component(kfsw_parent "${KFSW_WORKSPACE_ROOT}/.." ABSOLUTE)
    if(kfsw_parent STREQUAL KFSW_WORKSPACE_ROOT)
        get_filename_component(KFSW_WORKSPACE_ROOT "${KFSW_REPO_ROOT}/.." ABSOLUTE)
        break()
    endif()
    set(KFSW_WORKSPACE_ROOT "${kfsw_parent}")
endwhile()

# Select the west modules used by this application.
list(APPEND ZEPHYR_EXTRA_MODULES
    "${KFSW_WORKSPACE_ROOT}/kfsw-platform"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms/third_party/libcsp"
    "${KFSW_WORKSPACE_ROOT}/kfsw-comms"
    "${KFSW_WORKSPACE_ROOT}/kfsw-services"
    "${KFSW_WORKSPACE_ROOT}/kfsw-modules"
)

include("${KFSW_REPO_ROOT}/cmake/release.cmake")
# libcsp options that its Zephyr integration does not take from Kconfig, so
# this is the only place they can be set. Anything the integration does map
# belongs in Kconfig and must not be forced here: KFSW_CSP_HMAC used to be
# contradicted by a forced OFF on this line, and the build worked only because
# the integration happens to run later.
set(CSP_USE_RDP ON CACHE BOOL "" FORCE)
set(CSP_USE_PROMISC OFF CACHE BOOL "" FORCE)

list(APPEND EXTRA_GEN_EDT_ARGS --edtlib-Werror)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(kfsw LANGUAGES C)

function(kfsw_check_storage KFSW_STORAGE_BACKEND)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${ZEPHYR_BASE}/VERSION"
        "${ZEPHYR_BASE}/subsys/kvss/${KFSW_STORAGE_BACKEND}/${KFSW_STORAGE_BACKEND}.c"
    )
    include("${KFSW_REPO_ROOT}/cmake/verify-storage.cmake")
endfunction()

if(CONFIG_KFSW_STORAGE_ZMS)
    kfsw_check_storage(zms)
elseif(CONFIG_KFSW_BOOT_STORE)
    kfsw_check_storage(nvs)
endif()

target_compile_options(app PRIVATE "$<$<COMPILE_LANGUAGE:C>:-Wextra;-Werror>")

if(NOT CONFIG_KFSW_FWU_STANDARD AND NOT CONFIG_KFSW_FWU_LITE)
    message(WARNING
        "No firmware update front end is enabled. Include CONFIG_KFSW_FWU_STANDARD or CONFIG_KFSW_FWU_LITE.")
endif()

if(NOT TARGET kfsw_services)
    message(FATAL_ERROR
        "kfsw-services was not discovered as a Zephyr module")
endif()

if(NOT TARGET kfsw_comms)
    message(FATAL_ERROR
        "kfsw-comms was not discovered as a Zephyr module")
endif()

if(NOT ZEPHYR_KFSW_MODULES_MODULE_DIR)
    message(FATAL_ERROR
        "kfsw-modules was not discovered as a Zephyr module")
endif()

target_sources(app PRIVATE
    src/main.c
    src/startup_monitors.c
)
target_sources_ifdef(CONFIG_KFSW_CSP app PRIVATE src/startup_network.c)

if(CONFIG_KFSW_HIL_PROBES)
    target_sources(app PRIVATE ../tests/hil/fwu/probes.c)
    zephyr_link_libraries(
        -Wl,--wrap=kfsw_hk_collect
        -Wl,--wrap=kfsw_param_get_by_id
        -Wl,--wrap=kfsw_param_sample_all
        -Wl,--wrap=flash_area_flatten
        -Wl,--wrap=stream_flash_buffered_write
    )
endif()

# Core parameter tables, identifiers 1 to 24. They live in the composition
# layer because kfsw-platform and kfsw-comms sit below the parameter service.
target_sources_ifdef(CONFIG_KFSW_DEBUG_SHELL app PRIVATE
    src/shell/shell_pin.c
    src/shell/shell_prompt.c
)

# Replaces Zephyr's default handler: a crash leaves its address behind and
# restarts the board instead of halting it.
target_sources_ifdef(CONFIG_KFSW_LASTWORDS app PRIVATE
    src/fatal.c
)

# A native_sim node takes the time from the host.
if(CONFIG_KFSW_CSP AND CONFIG_BOARD_NATIVE_SIM)
    target_sources(app PRIVATE src/clock_host.c)
endif()

if(CONFIG_KFSW_DEBUG_SHELL AND CONFIG_KFSW_COMMAND)
    target_sources(app PRIVATE src/shell/shell_echo.c)
endif()

target_sources_ifdef(CONFIG_KFSW_PARAM app PRIVATE
    src/parameters/board_table.c
    src/parameters/system_table.c
    src/parameters/telemetry_table.c
)

if(CONFIG_KFSW_PARAM AND CONFIG_KFSW_CSP)
    target_sources(app PRIVATE src/parameters/csp_table.c)
endif()

if(CONFIG_KFSW_PARAM AND CONFIG_KFSW_STORAGE)
    target_sources(app PRIVATE src/parameters/storage_table.c)
endif()

if(CONFIG_KFSW_PARAM AND CONFIG_KFSW_WATCHDOG)
    target_sources(app PRIVATE src/parameters/watchdog_table.c)
endif()

target_sources_ifdef(CONFIG_KFSW_COMMAND app PRIVATE
    src/commands/command_definitions.c
)

# The allowlist is the security boundary of remote execution, so it is a
# composition file rather than a service default.
target_sources_ifdef(CONFIG_KFSW_REMEXEC app PRIVATE
    src/remexec/remexec_allowlist.c
)

if(CONFIG_KFSW_PARAM_TEST_DEFINITIONS)
    target_sources(app PRIVATE
        ../tests/support/parameter_definitions.c
    )
    target_include_directories(app PRIVATE
        ../tests/support/include
    )
endif()

if(CONFIG_KFSW_RADIO_UHF_SHELL OR (CONFIG_KFSW_DEBUG_SHELL AND CONFIG_KFSW_CSP))
    target_sources(app PRIVATE src/shell/shell_comms.c)
endif()

if(CONFIG_KFSW_DEBUG_SHELL)
    target_sources(app PRIVATE
        src/shell/shell_system.c
    )

    target_sources_ifdef(CONFIG_KFSW_CSP app PRIVATE src/shell/shell_csp.c)
    if(CONFIG_KFSW_CSP OR CONFIG_KFSW_COMMAND)
        target_sources(app PRIVATE src/shell/shell_remote.c)
    endif()
    target_sources_ifdef(CONFIG_KFSW_CSP_KISS_UART app PRIVATE
        src/shell/shell_uart.c
    )
    target_sources_ifdef(CONFIG_KFSW_CSP_CAN app PRIVATE
        src/shell/shell_can.c
    )
    target_sources_ifdef(CONFIG_KFSW_PARAM app PRIVATE
        src/shell/shell_param.c
    )
    target_sources_ifdef(CONFIG_KFSW_STORAGE app PRIVATE
        src/diagnostics/storage_diagnostics.c
        src/shell/shell_storage.c
    )
    target_sources_ifdef(CONFIG_KFSW_FTP app PRIVATE
        src/diagnostics/ftp_diagnostics.c
        src/shell/shell_ftp.c
    )
    target_sources_ifdef(CONFIG_KFSW_COMMAND app PRIVATE
        src/shell/shell_command.c
        src/shell/shell_registry.c
    )
    target_sources_ifdef(CONFIG_KFSW_GNDWDT app PRIVATE
        src/shell/shell_gndwdt.c
    )
    target_sources_ifdef(CONFIG_KFSW_RESMON app PRIVATE
        src/shell/shell_resmon.c
    )
    target_sources_ifdef(CONFIG_KFSW_SCRUB app PRIVATE
        src/shell/shell_scrub.c
    )
    target_sources_ifdef(CONFIG_KFSW_LIMITS app PRIVATE
        src/shell/shell_limits.c
    )
    target_sources_ifdef(CONFIG_KFSW_REMEXEC app PRIVATE
        src/shell/shell_remexec.c
    )
    target_sources_ifdef(CONFIG_KFSW_HK app PRIVATE
        src/shell/shell_hk.c
    )
    target_sources_ifdef(CONFIG_KFSW_FBO app PRIVATE
        src/shell/shell_fbo.c
    )
    target_sources_ifdef(CONFIG_KFSW_EVENT app PRIVATE
        src/shell/shell_event.c
    )
    if(CONFIG_KFSW_JOURNAL AND CONFIG_KFSW_COMMAND)
        target_sources(app PRIVATE src/shell/shell_journal.c)
    endif()
    target_sources_ifdef(CONFIG_KFSW_WATCHDOG app PRIVATE
        src/shell/shell_watchdog.c
    )
    target_sources_ifdef(CONFIG_KFSW_FWU_STANDARD app PRIVATE
        src/shell/shell_fwu.c
    )
    target_sources_ifdef(CONFIG_KFSW_FWU_LITE_CSP app PRIVATE
        src/shell/shell_fwu_lite.c
    )
    # Also where there is no recovery partition: the boot budget is read and
    # written here, and the hosted target carries it without a bootloader.
    if(CONFIG_KFSW_GOLDEN OR (CONFIG_KFSW_BOOT_STORE AND CONFIG_KFSW_PARAM))
        target_sources(app PRIVATE src/shell/shell_golden.c)
    endif()
    target_sources_ifdef(CONFIG_KFSW_HEALTH app PRIVATE
        src/shell/shell_health.c
    )
    target_sources_ifdef(CONFIG_KFSW_TABLE app PRIVATE
        src/shell/shell_table.c
    )
endif()

target_sources_ifdef(CONFIG_KFSW_CSP_LIVENESS app PRIVATE src/csp_liveness.c)

target_sources_ifdef(CONFIG_KFSW_HK app PRIVATE src/hk_entries.c)

target_include_directories(app PRIVATE src)

# The health slot list is read by kfsw-services, so its path has to reach every
# library and not only the application.
zephyr_include_directories(include)

target_link_libraries(app PRIVATE
    kfsw::platform
    kfsw::services
    kfsw::comms
)

if(CONFIG_KFSW_RADIO_UHF)
    if(NOT TARGET kfsw_radio_uhf)
        message(FATAL_ERROR
            "radio-uhf was enabled but kfsw-modules did not provide its target")
    endif()
    target_link_libraries(app PRIVATE kfsw::radio_uhf)
endif()

if(CONFIG_KFSW_BUTTON_TEST)
    if(NOT TARGET kfsw_button_test)
        message(FATAL_ERROR
            "button_test was enabled but kfsw-modules did not provide its target")
    endif()
    target_link_libraries(app PRIVATE kfsw::button_test)
endif()

if(CONFIG_KFSW_TEMP_EXAMPLE)
    if(NOT TARGET kfsw_temperature_sensor_example)
        message(FATAL_ERROR
            "the temperature example was enabled but kfsw-modules did not provide its target")
    endif()
    target_link_libraries(app PRIVATE kfsw::temperature_sensor_example)
endif()
