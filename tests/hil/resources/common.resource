*** Settings ***
Library    Collections
Library    OperatingSystem
Library    Process
Library    String
Library    Ground.py

*** Variables ***
${KFSW_REPO_DIR}      %{KFSW_REPO_DIR}
${KFSW_BUILD_ROOT}    %{KFSW_OUTPUT_ROOT=${KFSW_REPO_DIR}/../build}
${KFSW_PYTHON}        ${{__import__('sys').executable}}
# No numbered default: /dev/ttyACM0 is whichever board enumerated first, which
# on a bench with two of them is not the one under test. run.sh sets this from
# what preflight.sh discovered.
${DEBUG_SERIAL}       %{KFSW_DEBUG_SERIAL=}
${F746_DEBUG_SERIAL}    %{KFSW_F746_DEBUG_SERIAL=}
${FTDI_DEVICE}        %{KFSW_FTDI_DEVICE=}
${HOLYBRO_RADIO}      %{KGROUND_HOLYBRO_DEVICE=}

*** Keywords ***
Require Separate Board Port
    [Arguments]    ${device}    ${role}
    Skip If    not $device.startswith('/dev/serial/by-id/') or not os.path.exists($device)
    ...    ${role} requires a connected /dev/serial/by-id device.
    Skip If    os.path.realpath($device) == os.path.realpath($DEBUG_SERIAL)
    ...    ${role} cannot share the L496 debug console.

Check Preflight Ports
    [Documentation]    Robot command-line and variable-file values take precedence over suite defaults.
    [Arguments]    ${setting}    @{names}
    ${approved}=    Get Environment Variable    ${setting}    ${EMPTY}
    FOR    ${name}    IN    @{names}
        # A suite only defines the aliases it uses.
        ${port}=    Get Variable Value    ${name}    ${approved}
        Should Be Equal    ${port}    ${approved}    ${name} must match ${setting} checked by preflight.
    END

Prepare Board Fixture
    [Documentation]    Check optional fixtures before clearing the first selected image's saved routes.
    ${shape}=    Get Environment Variable    KFSW_HIL_SHAPE    ${EMPTY}
    IF    $shape == 'board-uart'
        ${wired}=    Get Environment Variable    KFSW_FTDI_BOARD    ${EMPTY}
        ${target}=    Set Variable If    'needs-f746' in $TEST_TAGS    nucleo_f746zg    nucleo_l496zg
        Skip If    ($wired or 'nucleo_l496zg') != $target    This case requires KFSW_FTDI_BOARD=${target}.
        Check Preflight Ports    KFSW_DIAGNOSTICS_SHELL    $BATCH_SHELL    $BENCH_SHELL
        Check Preflight Ports    KFSW_DIAGNOSTICS_KISS    $BATCH_KISS    $BENCH_KISS    $IPERF_DEVICE
    ELSE IF    $shape == 'radio'
        Check Preflight Ports    KGROUND_HOLYBRO_DEVICE    $HOLYBRO_RADIO
    END
    IF    $shape
        Check Preflight Ports    KFSW_DEBUG_SERIAL    $DEBUG_SERIAL
    END
    IF    $shape in ('board-uart', 'board-can') and 'needs-ftdi' in $TEST_TAGS
        Check Preflight Ports    KFSW_FTDI_DEVICE    $FTDI_DEVICE
    END
    IF    $shape in ('board-uart', 'board-can') and 'needs-f746' in $TEST_TAGS
        Check Preflight Ports    KFSW_F746_DEBUG_SERIAL    $F746_DEBUG_SERIAL
        Require Separate Board Port    ${F746_DEBUG_SERIAL}    F746 ST-LINK
    END
    IF    $shape not in ('board', 'board-can')    RETURN
    IF    'needs-ftdi' in $TEST_TAGS
        ${board}=    Get Environment Variable    KFSW_FTDI_BOARD    nucleo_l496zg
        Skip If    $board != 'nucleo_l496zg'    Two-link limits need an FTDI wired to the L496.
        Require Separate Board Port    ${FTDI_DEVICE}    Two-link limits FTDI
    END
    IF    'needs-can-bench' in $TEST_TAGS
        ${bench}=    Set Variable    ${KFSW_REPO_DIR}/tests/hil/stm32/nucleo-l496zg/can-bench.env
        Skip If    not os.path.isfile($bench) or not os.access($bench, os.R_OK)    Missing CAN bench settings at ${bench}
    END
    IF    'needs-signing-key' in $TEST_TAGS
        ${key}=    Get Environment Variable    KFSW_MCUBOOT_KEY    ${EMPTY}
        Skip If    not os.path.isfile($key) or not os.access($key, os.R_OK)    Missing MCUboot signing key.
    END
    ${prepared}=    Get Variable Value    ${BOARD_PARAMETERS_PREPARED}    ${FALSE}
    IF    'needs-baseline' in $TEST_TAGS
        Skip If    $prepared    A preceding case may have changed the prepared baseline. Run this case alone.
        RETURN
    END
    IF    'destructive' in $TEST_TAGS and not $prepared
        VAR    ${BOARD_PARAMETERS_PREPARED}    ${TRUE}    scope=GLOBAL
        ${result}=    Run Process    ${KFSW_REPO_DIR}/tests/hil/resources/clear-parameters.sh    stderr=STDOUT
        IF    $result.rc != 0
            Log    Saved parameters were not cleared. ${result.stdout}    WARN
        END
    END
    IF    'destructive' in $TEST_TAGS
        ${result}=    Run Process    ${KFSW_REPO_DIR}/tests/hil/resources/refill-attempts.sh    stderr=STDOUT
        IF    $result.rc != 0
            Log    Boot attempts were not refilled. ${result.stdout}    WARN
        END
    END

Run NUCLEO Boot Smoke
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/tests/hil-smoke.sh
    ...    nucleo_l496zg
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    ...    env:KFSW_SERIAL=${DEBUG_SERIAL}
    RETURN    ${result}

Prepare CAN Firmware Images
    [Documentation]    Builds the baseline and the candidate, installs the
    ...    baseline and confirms it. The other CAN scenarios reflash the board
    ...    with a plain image, so this has to run immediately before the update
    ...    test rather than once for the whole shape.
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/tests/hil/fwu/can-images.sh    install
    ...    stdout=${OUTPUT DIR}/can-fwu-images.out    stderr=STDOUT    timeout=2400
    ${text}=    Get File    ${OUTPUT DIR}/can-fwu-images.out
    Skip If    "CAN FWU IMAGES: NOT RUN" in $text    ${text}
    Should Be Equal As Integers    ${result.rc}    0    ${text}
    ${ground}=    Get Lines Containing String    ${text}    KFSW_FWU_CAN_GROUND=
    ${image}=    Get Lines Containing String    ${text}    KFSW_FWU_CAN_IMAGE=
    ${ground}=    Fetch From Right    ${ground}    =
    ${image}=    Fetch From Right    ${image}    =
    RETURN    ${ground.strip()}    ${image.strip()}

Run Physical UART CSP Smoke
    [Arguments]    ${target}=nucleo_l496zg
    @{arguments}=    Create List    --target    ${target}
    IF    $target == 'nucleo_f746zg'
        IF    $F746_DEBUG_SERIAL
            Append To List    ${arguments}    --serial    ${F746_DEBUG_SERIAL}
        END
    ELSE IF    $DEBUG_SERIAL
        Append To List    ${arguments}    --serial    ${DEBUG_SERIAL}
    END
    IF    $FTDI_DEVICE
        Append To List    ${arguments}    --ftdi    ${FTDI_DEVICE}
    END
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/tests/uart-csp-smoke.sh
    ...    @{arguments}
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    RETURN    ${result}

Run Holybro Raw Smoke
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/testbench/radio-uhf/holybro/raw-nucleo-smoke.sh
    ...    --radio
    ...    ${HOLYBRO_RADIO}
    ...    --serial
    ...    ${DEBUG_SERIAL}
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    RETURN    ${result}

Run Holybro Beacon Smoke
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/testbench/radio-uhf/holybro/beacon-smoke.sh
    ...    --radio
    ...    ${HOLYBRO_RADIO}
    ...    --serial
    ...    ${DEBUG_SERIAL}
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    RETURN    ${result}

Run Clock Smoke
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/tests/hil/stm32/nucleo-l496zg/clock-smoke.sh
    ...    --serial
    ...    ${DEBUG_SERIAL}
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    RETURN    ${result}

Run Diagnostics Reset Smoke
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/tests/hil/stm32/nucleo-l496zg/diagnostics-reset-smoke.sh
    ...    --serial
    ...    ${DEBUG_SERIAL}
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    RETURN    ${result}

Run Holybro CSP KISS Smoke
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/testbench/radio-uhf/holybro/csp-kiss-smoke.sh
    ...    --radio
    ...    ${HOLYBRO_RADIO}
    ...    --serial
    ...    ${DEBUG_SERIAL}
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    RETURN    ${result}

Run FWU Over Radio
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/tests/hil/fwu/fwu-over-radio.sh
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    ...    timeout=5400
    RETURN    ${result}

Run FWU Lite Smoke
    [Documentation]    csp_version selects the wire version. It is a keyword
    ...                argument rather than an env: option because Robot only
    ...                honours name=value as a named argument when it is
    ...                literal in the test data, never through a variable.
    [Arguments]    @{options}    ${csp_version}=${EMPTY}
    IF    $csp_version
        ${result}=    Run Process
        ...    ${KFSW_REPO_DIR}/tests/k-ground-fwu-lite-smoke.sh
        ...    @{options}
        ...    env:KFSW_CSP_VERSION=${csp_version}
        ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
        ...    stderr=STDOUT
        ...    timeout=900
    ELSE
        ${result}=    Run Process
        ...    ${KFSW_REPO_DIR}/tests/k-ground-fwu-lite-smoke.sh
        ...    @{options}
        ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
        ...    stderr=STDOUT
        ...    timeout=900
    END
    RETURN    ${result}

Run FWU FTP Route Smoke
    [Documentation]    csp_version selects the wire version. It is a keyword
    ...                argument rather than an env: option because Robot only
    ...                honours name=value as a named argument when it is
    ...                literal in the test data, never through a variable.
    [Arguments]    @{options}    ${csp_version}=${EMPTY}
    IF    $csp_version
        ${result}=    Run Process
        ...    ${KFSW_REPO_DIR}/tests/k-ground-fwu-ftp-smoke.sh
        ...    @{options}
        ...    env:KFSW_CSP_VERSION=${csp_version}
        ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
        ...    stderr=STDOUT
        ...    timeout=900
    ELSE
        ${result}=    Run Process
        ...    ${KFSW_REPO_DIR}/tests/k-ground-fwu-ftp-smoke.sh
        ...    @{options}
        ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
        ...    stderr=STDOUT
        ...    timeout=900
    END
    RETURN    ${result}

Run Param Tables Smoke
    ${cached}=    Get Variable Value    ${PARAM_TABLES_RESULT}    ${NONE}
    IF    $cached is not None
        RETURN    ${cached}
    END
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/tests/param-tables-smoke.sh
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    ...    timeout=120
    Set Suite Variable    ${PARAM_TABLES_RESULT}    ${result}
    RETURN    ${result}

Run Param Tables Smoke On Serial
    ${result}=    Run Process
    ...    ${KFSW_REPO_DIR}/tests/param-tables-smoke.sh
    ...    --serial
    ...    ${DEBUG_SERIAL}
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out
    ...    stderr=STDOUT
    ...    timeout=120
    RETURN    ${result}

HIL Command Should Pass
    [Arguments]    ${result}    ${success_marker}
    Log    ${result.stdout}
    Should Be Equal As Integers    ${result.rc}    0    msg=${result.stdout}
    Should Contain    ${result.stdout}    ${success_marker}
