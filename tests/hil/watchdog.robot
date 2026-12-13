*** Settings ***
Documentation    Hosted application stall, watchdog expiry and CSP recovery over PTY KISS.
...              native_sim reports a software reset cause; no silicon reset evidence.
Resource         resources/ground.resource

*** Test Cases ***
A Stalled Application Resets And Returns Over CSP
    [Tags]    software    watchdog    recovery    csp
    Require Hosted Ground Dependencies
    ${result}=    Run Process    ${KFSW_PYTHON}    ${KFSW_REPO_DIR}/tests/recovery-smoke.py
    ...    watchdog    --executable    ${KFSW_BUILD_ROOT}/tests/linux-recovery/zephyr/zephyr.exe
    ...    --output    ${OUTPUT DIR}/watchdog-recovery
    ...    stdout=${OUTPUT DIR}/watchdog-recovery.out    stderr=STDOUT    timeout=420
    HIL Command Should Pass    ${result}    WATCHDOG RECOVERY RESULT: PASS
