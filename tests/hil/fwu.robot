*** Settings ***
Documentation    Firmware update over both routes: a put to the reserved name
...              through file transfer, and block by block through FWU lite.
...              Hosted cases use PTY KISS, proving software exchange, not flash swaps or RF.
...              The physical CAN case checks the wired bus and slots, not a radio path.
Resource         resources/ground.resource

*** Variables ***
${FWU_CAN_GROUND}      %{KFSW_FWU_CAN_GROUND=}
${FWU_CAN_IMAGE}       %{KFSW_FWU_CAN_IMAGE=}
${FWU_CAN_REVISION}    %{KFSW_FWU_CAN_REVISION=fwu-can-after}
${FWU_CAN_OUTPUT}      %{KFSW_FWU_CAN_OUTPUT=${OUTPUT DIR}/fwu-can}

*** Test Cases ***
CAN Update Keeps Both Images Readable
    [Documentation]    Uploads through FTP and FWU lite, compares slot files,
    ...    reverts a trial, then confirms and reboots the candidate.
    [Tags]    physical    nucleo    can    fwu    ftp    needs-can
    [Setup]    Prepare CAN Update
    ${FWU_CAN_GROUND}    ${FWU_CAN_IMAGE}=    Prepare CAN Firmware Images
    # The interpreter matters: the fixture spawns a helper that needs littlefs,
    # which only the workspace environment has.
    ${result}=    Run Process    ${KFSW_PYTHON}
    ...    ${KFSW_REPO_DIR}/tests/hil/fwu/can-update.py
    ...    --ground    ${FWU_CAN_GROUND}
    ...    --image    ${FWU_CAN_IMAGE}
    ...    --revision    ${FWU_CAN_REVISION}
    ...    --serial    ${DEBUG_SERIAL}
    ...    --interface    %{KFSW_CAN_INTERFACE=can0}
    ...    --output    ${FWU_CAN_OUTPUT}
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out    stderr=STDOUT    timeout=1800
    HIL Command Should Pass    ${result}    CAN FWU RESULT: PASS

Interrupted CAN Updates Spend One Boot Attempt Per Reset
    [Documentation]    Refills the boot budget before each of eight FTP/lite cut
    ...    resets, checks exactly one attempt spent and unchanged primary readback.
    [Tags]    physical    nucleo    can    fwu    needs-can
    ${result}=    Run Process    ${KFSW_REPO_DIR}/tests/hil/fwu/can-interruptions.sh
    ...    ${OUTPUT DIR}/can-interruptions
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out    stderr=STDOUT    timeout=10800
    Log    ${result.stdout}
    Should Be Equal As Integers    ${result.rc}    0    msg=${result.stdout}
    Skip If    "CAN INTERRUPTIONS RESULT: NOT RUN" in $result.stdout    ${result.stdout}
    Should Contain    ${result.stdout}    CAN acceptance: PASS
    FOR    ${protocol}    IN    ftp    lite
        FOR    ${boundary}    IN    erase 1    erase 80    write 512    write 65536
            Should Contain    ${result.stdout}    Reset test: ${protocol} ${boundary}: PASS
        END
    END

Direct Upload Carries An Image Between Two Nodes
    [Documentation]    Sends an image over CSP block by block and checks that the
    ...    receiving node has the same byte count and checksum.
    [Tags]    software    fwu    fwu-lite    csp
    Require Hosted Ground Dependencies
    ${result}=    Run FWU Lite Smoke
    HIL Command Should Pass    ${result}    K-GROUND FWU-LITE RESULT: PASS
    Should Match Regexp    ${result.stdout}    crc32=[0-9a-f]{8} bytes=20017(?![0-9]) blocks=126(?![0-9]) resent=[0-9]+

Direct Upload Recovers From A Link That Drops Bytes
    [Documentation]    The same transfer over a bridge that drops runs of bytes.
    ...    At least one block must be resent.
    [Tags]    software    fwu    fwu-lite    csp    lossy
    Require Hosted Ground Dependencies
    ${result}=    Run FWU Lite Smoke    --lossy
    HIL Command Should Pass    ${result}    K-GROUND FWU-LITE RESULT: PASS
    Should Match Regexp    ${result.stdout}    crc32=[0-9a-f]{8} bytes=20017(?![0-9]) blocks=126(?![0-9]) lossy=yes resent=[1-9][0-9]*
    Should Not Contain    ${result.stdout}    resent=0

File Transfer Route Reaches The Update Service
    [Documentation]    A put to the reserved name goes to the update slot
    ...    instead of a file.
    [Tags]    software    fwu    ftp
    Require Hosted Ground Dependencies
    ${result}=    Run FWU FTP Route Smoke
    HIL Command Should Pass    ${result}    K-GROUND FWU-FTP RESULT: PASS
    Should Match Regexp    ${result.stdout}    crc32=[0-9a-f]{8} bytes=20017(?![0-9]) blocks=105(?![0-9]) resent=[0-9]+

File Transfer Update Recovers From A Link That Drops Bytes
    [Documentation]    FTP retries preserve the image over a PTY bridge dropping bytes.
    [Tags]    software    fwu    ftp    lossy
    Require Hosted Ground Dependencies
    ${result}=    Run FWU FTP Route Smoke    --lossy
    HIL Command Should Pass    ${result}    K-GROUND FWU-FTP RESULT: PASS
    Should Match Regexp    ${result.stdout}    crc32=[0-9a-f]{8} bytes=20017(?![0-9]) blocks=105(?![0-9]) lossy=yes resent=[1-9][0-9]*

CSP 1 Direct Upload Reaches The Receiver
    [Tags]    software    csp1    fwu    fwu-lite
    Require Hosted Ground Dependencies
    ${result}=    Run FWU Lite Smoke    csp_version=1
    HIL Command Should Pass    ${result}    K-GROUND FWU-LITE RESULT: PASS
    Should Match Regexp    ${result.stdout}    crc32=([0-9a-f]{8}) bytes=20017(?![0-9]) blocks=126(?![0-9]) resent=[0-9]+
    Should Contain    ${result.stdout}    16:fwu_received = 20017
    ${crc}=    Evaluate    __import__('re').search(r'RESULT: PASS crc32=([0-9a-f]{8})', $result.stdout)[1]
    Should Contain    ${result.stdout}    16:fwu_actual_crc = 0x${crc}
    Should Contain    ${result.stdout}    16:fwu_expected_crc = 0x${crc}

CSP 1 Direct Upload Recovers From Lost Bytes
    [Tags]    software    csp1    fwu    fwu-lite    lossy
    Require Hosted Ground Dependencies
    ${result}=    Run FWU Lite Smoke    --lossy    csp_version=1
    HIL Command Should Pass    ${result}    K-GROUND FWU-LITE RESULT: PASS
    Should Match Regexp    ${result.stdout}    crc32=([0-9a-f]{8}) bytes=20017(?![0-9]) blocks=126(?![0-9]) lossy=yes resent=[1-9][0-9]*
    Should Contain    ${result.stdout}    16:fwu_received = 20017
    ${crc}=    Evaluate    __import__('re').search(r'RESULT: PASS crc32=([0-9a-f]{8})', $result.stdout)[1]
    Should Contain    ${result.stdout}    16:fwu_actual_crc = 0x${crc}
    Should Contain    ${result.stdout}    16:fwu_expected_crc = 0x${crc}

CSP 1 File Transfer Update Reaches The Receiver
    [Tags]    software    csp1    fwu    ftp
    Require Hosted Ground Dependencies
    ${result}=    Run FWU FTP Route Smoke    csp_version=1
    HIL Command Should Pass    ${result}    K-GROUND FWU-FTP RESULT: PASS
    Should Match Regexp    ${result.stdout}    crc32=([0-9a-f]{8}) bytes=20017(?![0-9]) blocks=105(?![0-9]) resent=[0-9]+
    Should Contain    ${result.stdout}    16:fwu_received = 20017
    ${crc}=    Evaluate    __import__('re').search(r'RESULT: PASS crc32=([0-9a-f]{8})', $result.stdout)[1]
    Should Contain    ${result.stdout}    16:fwu_actual_crc = 0x${crc}
    Should Contain    ${result.stdout}    16:fwu_expected_crc = 0x${crc}

CSP 1 File Transfer Update Recovers From Lost Bytes
    [Tags]    software    csp1    fwu    ftp    lossy
    Require Hosted Ground Dependencies
    ${result}=    Run FWU FTP Route Smoke    --lossy    csp_version=1
    HIL Command Should Pass    ${result}    K-GROUND FWU-FTP RESULT: PASS
    Should Match Regexp    ${result.stdout}    crc32=([0-9a-f]{8}) bytes=20017(?![0-9]) blocks=105(?![0-9]) lossy=yes resent=[1-9][0-9]*
    Should Contain    ${result.stdout}    16:fwu_received = 20017
    ${crc}=    Evaluate    __import__('re').search(r'RESULT: PASS crc32=([0-9a-f]{8})', $result.stdout)[1]
    Should Contain    ${result.stdout}    16:fwu_actual_crc = 0x${crc}
    Should Contain    ${result.stdout}    16:fwu_expected_crc = 0x${crc}

Hosted FTP Update Recovers After Erased Page 1
    [Tags]    software    fwu    interrupted    ftp
    Hosted Update Should Recover    ftp    erase-1

Hosted FTP Update Recovers After Erased Page 80
    [Tags]    software    fwu    interrupted    ftp
    Hosted Update Should Recover    ftp    erase-80

Hosted FTP Update Recovers After Written Byte 512
    [Tags]    software    fwu    interrupted    ftp
    Hosted Update Should Recover    ftp    write-512

Hosted FTP Update Recovers After Written Byte 65536
    [Tags]    software    fwu    interrupted    ftp
    Hosted Update Should Recover    ftp    write-65536

Hosted Lite Update Recovers After Erased Page 1
    [Tags]    software    fwu    interrupted    fwu-lite
    Hosted Update Should Recover    lite    erase-1

Hosted Lite Update Recovers After Erased Page 80
    [Tags]    software    fwu    interrupted    fwu-lite
    Hosted Update Should Recover    lite    erase-80

Hosted Lite Update Recovers After Written Byte 512
    [Tags]    software    fwu    interrupted    fwu-lite
    Hosted Update Should Recover    lite    write-512

Hosted Lite Update Recovers After Written Byte 65536
    [Tags]    software    fwu    interrupted    fwu-lite
    Hosted Update Should Recover    lite    write-65536

*** Keywords ***
Prepare CAN Update
    [Documentation]    Reject old evidence before clearing parameters or installing the baseline.
    Should Be True    $FWU_CAN_OUTPUT and not os.path.lexists($FWU_CAN_OUTPUT)
    ...    KFSW_FWU_CAN_OUTPUT must name a new directory. Selected path is '${FWU_CAN_OUTPUT}'.
    Prepare Board Fixture

Hosted Update Should Recover
    [Arguments]    ${protocol}    ${checkpoint}
    Require Hosted Ground Dependencies
    ${result}=    Run Process    ${KFSW_PYTHON}    ${KFSW_REPO_DIR}/tests/fwu-smoke.py
    ...    --protocol    ${protocol}    --interrupt    ${checkpoint}
    ...    env:KFSW_CSP_VERSION=2
    ...    env:KGROUND_BUILD_ROOT=${OUTPUT DIR}/fwu-interrupted
    ...    stdout=${OUTPUT DIR}/${TEST NAME}.out    stderr=STDOUT    timeout=1800
    Log    ${result.stdout}
    Should Be Equal As Integers    ${result.rc}    0    msg=${result.stdout}
    Should Contain    ${result.stdout}    HOSTED INTERRUPTION: PASS protocol=${protocol} checkpoint=${checkpoint} bytes=131089 swap_scheduled=no
