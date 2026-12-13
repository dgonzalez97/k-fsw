*** Settings ***
Documentation    Corrupt hosted LittleFS leaves CSP commands available and storage disabled.
...              Reboot preserves corrupt media; no automatic formatting or hardware evidence.
Resource         resources/ground.resource

*** Test Cases ***
Corrupt LittleFS Leaves The Node Commandable
    [Tags]    software    filesystem    recovery    csp
    Require Hosted Ground Dependencies
    ${result}=    Run Process    ${KFSW_PYTHON}    ${KFSW_REPO_DIR}/tests/recovery-smoke.py
    ...    filesystem    --executable    ${KFSW_BUILD_ROOT}/linux/zephyr/zephyr.exe
    ...    --output    ${OUTPUT DIR}/filesystem-recovery
    ...    stdout=${OUTPUT DIR}/filesystem-recovery.out    stderr=STDOUT    timeout=780
    HIL Command Should Pass    ${result}    FILESYSTEM RECOVERY RESULT: PASS
