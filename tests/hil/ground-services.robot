*** Settings ***
Documentation    Ground operator requests over hosted PTY KISS; software evidence only.
Resource         resources/ground.resource

*** Test Cases ***
Ground Parameters And Remote Housekeeping Keep Their Reply Checks
    [Documentation]    PARAM writes, read-only and range validation; remote HK definition,
    ...    scheduled collection and missing-report refusal. Sample readback uses the flight console.
    [Tags]    software    ground    ground-services    param    hk
    Require Hosted Ground Dependencies
    ${result}=    Run Process    ${KFSW_PYTHON}    ${KFSW_REPO_DIR}/tests/ground-services-smoke.py
    ...    --only    param-and-hk    stdout=${OUTPUT DIR}/ground-services.out    stderr=STDOUT    timeout=420
    HIL Command Should Pass    ${result}    GROUND SERVICES RESULT: PASS

Route Confirmation And Rollback Survive Hosted Restarts
    [Tags]    software    ground    ground-services    csp    persistence    recovery
    Require Hosted Ground Dependencies
    ${result}=    Run Process    ${KFSW_PYTHON}    ${KFSW_REPO_DIR}/tests/ground-services-smoke.py
    ...    --only    routes    stdout=${OUTPUT DIR}/routes.out    stderr=STDOUT    timeout=420
    HIL Command Should Pass    ${result}    GROUND SERVICES RESULT: PASS

FTP Replacement Survives A Hosted Restart
    [Tags]    software    ground    ground-services    ftp    persistence
    Require Hosted Ground Dependencies
    ${result}=    Run Process    ${KFSW_PYTHON}    ${KFSW_REPO_DIR}/tests/ground-services-smoke.py
    ...    --only    ftp-replacement    stdout=${OUTPUT DIR}/ftp-replacement.out    stderr=STDOUT    timeout=420
    HIL Command Should Pass    ${result}    GROUND SERVICES RESULT: PASS

Temperature Clear Preserves The Alarm Threshold
    [Tags]    software    ground    ground-services    temperature    command    hk
    ${image}=    Get Environment Variable    KFSW_TEMPERATURE_IMAGE
    ...    ${KFSW_BUILD_ROOT}/linux+linux-temperature/zephyr/zephyr.exe
    File Should Exist    ${image}    Missing ${image}. Run ./k-fsw/tools/kfsw-linux build --profile linux-temperature
    ${result}=    Run Process    ${KFSW_PYTHON}    ${KFSW_REPO_DIR}/tests/temperature-smoke.py
    ...    --executable    ${image}
    ...    stderr=STDOUT    timeout=45
    HIL Command Should Pass    ${result}    TEMPERATURE RESULT: PASS

Silence Expires The Ground Watchdog And Reboots The Node
    [Documentation]    Coarse native_sim ticks accelerate the normal two-hour minimum.
    ...    The existing Ground Watchdog Accepts A Peer And Refuses Itself case covers feeds over KISS.
    [Tags]    software    ground    ground-services    gndwdt
    Run Hosted Fixture    gndwdt-expiry-smoke.sh    GNDWDT EXPIRY RESULT: PASS
