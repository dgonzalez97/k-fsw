*** Settings ***
Documentation    Operator-style command execution through robot-terminal-runner.
Resource         resources/terminal.resource
Resource         resources/ground.resource
Test Teardown    Close KFSW Terminal
Test Tags        software

*** Test Cases ***
KFSW Linux Can Command Remote CSP Node
    [Tags]    terminal    shell    csp
    Open KFSW Linux CSP Console
    Execute KFSW Command    status    K-FSW status
    Execute KFSW Command    version    K-FSW:
    Execute KFSW Command    csp info    CSP node: 1
    Execute KFSW Command    csp routes    0/0 -> KISS direct
    Execute KFSW Command    csp ping 2    CSP ping 2: success
    Execute KFSW Command    param get 2 test_u32    2:test_u32 = 42
    Execute KFSW Command    param set 2 test_u32 1234    2:test_u32 = 1234
    Execute KFSW Command    param get 2 test_u32    2:test_u32 = 1234

KFSW Linux Rejects Invalid Remote Parameter Operations
    [Tags]    terminal    shell    csp    param
    Open KFSW Linux CSP Console
    Execute KFSW Command
    ...    param get 2 missing
    ...    get: parameter 'missing' not found
    Execute KFSW Command
    ...    param set 2 board_node_id 7
    ...    set: parameter 'board_node_id' is read-only

KFSW Linux Storage Is Ready And Writable
    [Tags]    terminal    shell    storage
    Open KFSW Linux CSP Console
    Execute KFSW Command    storage info    mount_point: /kfsw
    Execute KFSW Command    storage info    ready: yes
    Execute KFSW Command    storage test    Storage test: PASS

KFSW Linux Transfers Files Through Remote CSP Node
    [Tags]    terminal    shell    csp    ftp    storage
    Open KFSW Linux CSP Console
    Execute KFSW Command
    ...    ftp generate /build/robot.bin 1024
    ...    FTP generate /build/robot.bin: PASS
    Execute KFSW Command    ftp mkdir 2 /robot    FTP mkdir 2 /robot: PASS
    Execute KFSW Command
    ...    ftp put 2 /build/robot.bin /robot/upload.bin
    ...    FTP put 2 /build/robot.bin -> /robot/upload.bin: PASS
    Execute KFSW Command
    ...    ftp stat 2 /robot/upload.bin
    ...    bytes: 1024
    Execute KFSW Command    ftp ls 2 /robot    entries: 1
    Execute KFSW Command
    ...    ftp get 2 /robot/upload.bin /build/robot-returned.bin
    ...    FTP get 2 /robot/upload.bin -> /build/robot-returned.bin: PASS
    Execute KFSW Command
    ...    ftp verify /build/robot.bin /build/robot-returned.bin
    ...    FTP verify /build/robot.bin /build/robot-returned.bin: PASS
    Execute KFSW Command
    ...    ftp get 2 /robot/missing.bin /build/missing.bin
    ...    FTP get 2 /robot/missing.bin: not found
    Execute KFSW Command
    ...    ftp stat 2 ../params/parameters.dat
    ...    invalid path/request
    Execute KFSW Command    csp ping 2    CSP ping 2: success
    Execute KFSW Command    param get 2 test_u32    2:test_u32 = 42

KFSW Linux Persists Parameters Across Restart
    [Tags]    terminal    shell    storage    param    persistence
    Open KFSW Linux Persistence Console
    Execute KFSW Command    param get test_u32    test_u32 = 42
    Execute KFSW Command    param set test_u32 1234    test_u32 = 1234
    Execute KFSW Command    param save    Parameter snapshot save: PASS
    Restart KFSW Persistence Console
    Execute KFSW Command    param get test_u32    test_u32 = 1234
    Execute KFSW Command    param defaults    saved snapshot unchanged
    Execute KFSW Command    param get test_u32    test_u32 = 42
    Execute KFSW Command    param load    Parameter snapshot load: PASS
    Execute KFSW Command    param get test_u32    test_u32 = 1234
    Execute KFSW Command    param clear    RAM unchanged
    Restart KFSW Persistence Console
    Execute KFSW Command    param get test_u32    test_u32 = 42

Operator Commands The Flight Node From The Ground Shell
    [Documentation]    Hosted k-ground sends over PTY KISS; no physical UART or RF evidence.
    [Tags]    terminal    ground    csp
    Require Hosted Ground Dependencies
    Open KFSW Ground Console
    Execute KFSW Command    status 1    k-fsw:
    KFSW Terminal Output Should Contain    kfsw-platform:
    KFSW Terminal Output Should Contain    kfsw-services:
    KFSW Terminal Output Should Contain    kfsw-comms:
    KFSW Terminal Output Should Contain    kfsw-modules:
    KFSW Terminal Output Should Contain    kfsw-libcsp:
    KFSW Terminal Output Should Contain    kfsw-libparam:
    Execute KFSW Command    csp ping 1    CSP ping 1: success
    Execute KFSW Command    event tail 1 999    event_tail: failed, no record at age 999
    Execute KFSW Command    param whichtables 1    Uploaded table files, adoptions and reverts
    Execute KFSW Command    csp reboot 1 1234    denied

KFSW Linux Releases A Scheduled Command When Its Deadline Passes
    [Documentation]    What an operator does with no pass in sight: leave a
    ...    command behind and come back to find out whether it ran.
    [Tags]    terminal    shell    fbo    schedule
    Open KFSW Linux CSP Console
    Execute KFSW Command    fbo sched status    entries: 0/8
    Execute KFSW Command    fbo sched add +3 0 "noop"    fbo_sched_add: ok
    Execute KFSW Command    fbo sched list    node=0 scheduled noop
    Execute KFSW Command    param get fbo_sched_entries    fbo_sched_entries = 1
    Wait Until Keyword Succeeds
    ...    30s
    ...    2s
    ...    Execute KFSW Command
    ...    fbo sched status
    ...    releases: 1
    Execute KFSW Command    fbo sched list    node=0 completed noop
    Execute KFSW Command    param get fbo_sched_releases    fbo_sched_releases = 1

KFSW Linux Refuses A Repeated Upload And Cancels An Entry
    [Documentation]    An uplink that arrives twice must not queue the command
    ...    twice, and a cancel must never claim to have stopped something that
    ...    already finished.
    [Tags]    terminal    shell    fbo    schedule
    Open KFSW Linux CSP Console
    Execute KFSW Command    fbo sched add +600 0 "noop"    fbo_sched_add: ok (index=0
    Execute KFSW Command    fbo sched add +600 0 "noop"    repeated=yes
    Execute KFSW Command    param get fbo_sched_entries    fbo_sched_entries = 1
    Execute KFSW Command    fbo sched cancel 0    cancelled=0
    Execute KFSW Command    fbo sched list    cancelled noop
    Execute KFSW Command    fbo sched cancel 0    fbo_sched_cancel: busy
    Execute KFSW Command    fbo sched clear    dropped=1
    Execute KFSW Command    fbo sched status    entries: 0/8
