# Architecture<!-- {#architecture} -->

## Repositories

`k-fsw` combines four libraries into a flight application.

| Repository | Contents |
| --- | --- |
| `k-fsw` | Application startup, target configuration, shell adapters, tools, integration tests, docs, and `west.yml` |
| `kfsw-platform` | Time, reset cause, watchdog, retained reset notes, and storage over Zephyr |
| `kfsw-services` | Boot, logging, parameters, persistence, files, commands, events, health, housekeeping, and firmware update |
| `kfsw-comms` | libcsp setup, one router, routes, UART/KISS and CAN interfaces |
| `kfsw-modules` | Device and subsystem clients, including UHF, button/LED, and temperature examples |

Keep shared code in the library that provides the feature. Shell handlers parse arguments,
call the public API and print the result.

| Upstream | Supplies |
| --- | --- |
| Zephyr | Kernel, drivers, filesystem integration, shell and build tools |
| [libcsp](https://github.com/libcsp/libcsp) | Network stack |
| [libparam](https://github.com/spaceinventor/libparam) | Remote parameter codec |

The manifest pins K-FSW forks of libcsp and libparam. Each keeps its upstream licence.

## Dependencies

Calls only follow the arrows. A dashed arrow requires the option on its label. Every layer
also calls Zephyr directly.

```mermaid
flowchart TB
    APP["k-fsw app: main.c, tables, shell adapters"]
    MOD["kfsw-modules: radio-uhf, temperature, gpredict, button-test"]
    SVC["kfsw-services: boot, log, PARAM, commands, HK, FWU, health"]
    COMMS["kfsw-comms: CSP setup, router, KISS, CAN"]
    PLAT["kfsw-platform: time, storage, reset cause, watchdog"]
    LIBPARAM["libparam fork"]
    LIBCSP["libcsp fork"]
    ZEPHYR["Zephyr: kernel, drivers, filesystems, shell"]

    APP --> MOD
    APP --> SVC
    APP --> COMMS
    MOD --> SVC
    MOD -. KFSW_RADIO_UHF_CRYPTO .-> COMMS
    SVC -. KFSW_CSP .-> COMMS
    SVC -. KFSW_PARAM_CSP .-> LIBPARAM
    SVC --> PLAT
    COMMS --> LIBCSP
    COMMS --> PLAT
    PLAT --> ZEPHYR
```

| Component | Links | Source |
| --- | --- | --- |
| `kfsw-comms` | `kfsw::platform` and `csp` | `kfsw-comms/CMakeLists.txt`. Its `zephyr/module.yml` depends on `kfsw-platform` and `libcsp`. |
| `kfsw-services` | `kfsw::platform` always, `kfsw::comms` only with `CONFIG_KFSW_CSP`, the libparam codec only with `CONFIG_KFSW_PARAM_CSP` | `kfsw-services/CMakeLists.txt` |
| Each module | `kfsw::platform` and `kfsw::services` | |
| `radio-uhf` | Also `kfsw::comms` and mbedTLS for its link encryption | `kfsw-modules/radio-uhf/CMakeLists.txt` |
| Application | All of them | `app/CMakeLists.txt` |

- A service never includes a module header, so a module can be turned off in Kconfig.
- PARAM, FTP and the command server bind their own CSP ports. The router only delivers
  packets to them.

Local parameters and persistence can run with CSP disabled.

```text
CONFIG_KFSW_PARAM=y
CONFIG_KFSW_PARAM_PERSISTENCE=y
CONFIG_KFSW_STORAGE=y
CONFIG_KFSW_PARAM_CSP=n
CONFIG_KFSW_CSP=n
```

FTP needs CSP and storage. The remote parameter adapter needs CSP and the local parameter
core. Kconfig checks these dependencies.

## Configuration

| Input | Sets |
| --- | --- |
| `west.yml` | Exact dependency revisions |
| `config/targets/<target>.env` | Zephyr board and local tool defaults |
| `app/prj.conf`, board `.conf`, profile `.conf` | Enabled software and defaults |
| Board devicetree and overlays | Devices, wiring, and flash partitions |
| `app/src/main.c` | Startup sequence, failure count and health reporting |
| `app/src/startup_network.c` | CSP setup, router and remote servers |
| `app/src/startup_monitors.c` | Housekeeping, local monitors and health registration |

Use `west manifest --resolve` to inspect revisions. See @ref targets for profiles and
@ref zephyr_integration for generated configuration.

## Device modules

A module has its own device state, public API and parameter table.

| Module | Function |
| --- | --- |
| `radio-uhf` | Reports the selected Holybro SiK identity and expected serial configuration. The UART/KISS data path is in `kfsw-comms`. |
| `button_test` | Handles debouncing, the press count, the last press time and the LED state. Table 67 exposes its values. Use `kfsw_button_test_get_status()` for a consistent snapshot of all five fields. |
| `temperature-sensor-example` | Reads a configured sensor and publishes samples and status in table 51. |
| `gpredict` | Follows a pass on a ground station. Takes the bearings and frequencies Gpredict sends over the hamlib protocols, holds or parks the antenna when they stop, and reports its state in table 52. |

**Hardware.** Select it in devicetree, never by board name. Board or SoC-specific code lives in
`kfsw-platform/boards/<board>/` with a generic unsupported fallback.

**Shell.** A module owns its shell handlers and its own `*_SHELL` Kconfig option.
`comms uhf status` remains available without CSP.

**Sensors.** Modules share the platform sensor workqueue by default.

- A module may opt into a private queue (default off) when measured latency requires it.
- Sensor I/O stays outside cache locks. Readers copy state without touching hardware.
- A blocked sensor delays the others, so sample age and validity must expose stale readings.

## Application startup

To check a startup, look for `@SERVICES ok failures=0` and then `@READY`. The diagram shows the
path with `CONFIG_KFSW_APP_STARTUP_SUPERVISION`, the default when health is on.

```mermaid
flowchart TD
    RESET["Reset"]
    MCUBOOT["MCUboot: validate slot0, swap or revert"]
    DRIVERS["Zephyr PRE_KERNEL and POST_KERNEL drivers"]
    CAPTURE["POST_KERNEL 51: reset cause and last words"]
    BUDGET{"MCUboot hook: primary valid and attempts left?"}
    GOLDEN["Validate and execute Golden in place"]
    WDT["main: arm the watchdog, keep-alive on the system workqueue"]
    SUPER["health thread takes the watchdog over and times startup stages"]
    STORE["Storage, boot diagnostics, PARAM and saved values"]
    SERVICES["Modules, commands, CSP router and servers, HK, monitors"]
    READYWORK["Shell, supply watch, host clock, journal"]
    HEALTH["kfsw_health_start: runtime supervision"]
    READY["@SERVICES, @BOOT, @READY"]
    LOOP["Main loop reports to health"]

    RESET --> MCUBOOT
    MCUBOOT --> BUDGET
    BUDGET -- "invalid primary or zero budget" --> GOLDEN
    BUDGET -- "primary or trial" --> DRIVERS
    GOLDEN --> DRIVERS
    DRIVERS --> CAPTURE
    CAPTURE --> WDT
    WDT --> SUPER
    SUPER --> STORE
    STORE --> SERVICES
    SERVICES --> READYWORK
    READYWORK --> HEALTH
    HEALTH --> CHECK["Optional trial confirmation and stability tracking"]
    CHECK --> READY
    READY --> LOOP
```

**Bootloader.** Only the MCUboot profiles have one (@ref firmware_update). KFSW-Linux and the plain
NUCLEO build start the image directly and do not count boots.

- MCUboot checks the primary slot's signature on every boot. It reverts an unconfirmed trial on the
  next reset.
- The NUCLEO hook counts each primary start after swaps/reverts.
- A valid trial still runs at zero budget. Store faults keep a valid primary running without
  counting.

**Zephyr init levels**

| Hook | `POST_KERNEL` | Action |
| --- | --- | --- |
| `capture_reset` (`kfsw-services/src/boot.c`) | 51 | Reads and clears the hardware reset cause and takes the last-words note from retained RAM |
| `load_entry` (`boot_budget.c`) | 52 | Caches MCUboot entry evidence. Does not count or select an image. |

The application starts the stability timer at readiness and retries a failed start in its reporting
loop. Golden does not refill itself. @ref firmware_update gives the budget and error paths.

**`main()`** (`app/src/main.c`) runs these stages, each only when its feature is enabled. Stage names
and budgets are in @ref health-guide. The budgets are provisional.

1. Arm the hardware watchdog and start its keep-alive on the system workqueue, so a later hang still
   ends in a reset.
2. Call `kfsw_health_startup_begin()`. The `health` thread takes the watchdog over.
   - A stage past its budget, a failed or unacknowledged takeover, or a missing watchdog latches a
     startup failure and starves the watchdog for good.
   - Without startup supervision this step is skipped and health takes over in step 11.
3. Mount storage, record the boot in the trial diagnostics and mount the temporary filesystem if present.
4. Register the parameter tables, restore saved values and count the restart.
5. Initialize device modules and file based operations.
6. Register command definitions.
7. Initialize CSP and its interfaces, apply stored routes and start the PARAM server. Start the router,
   then the remote log, FTP, FWU lite, remote execution and command servers.
8. Initialize housekeeping and start its collector and server.
9. Start the resource monitor, image scrub, limits and the ground watchdog.
10. Register the main loop and the optional CSP router probe with health.
11. Apply shell settings, watch the supply, set the native host clock and start the journal.
    - `kfsw_health_start()` begins runtime supervision of the registered components.
    - Check trial confirmation policy and start stability tracking where configured.
12. Print `@SERVICES` with the startup error count, then `@BOOT`, `@SOURCE` and `@READY`, and enter the
    loop that reports to health.

The shell prompt can appear before `@READY`, so wait for the marker. If the log shows
`@SERVICES degraded failures=N`, read the lines before it and check `storage info`, `csp info` or the
affected service's status. `N` counts errors, and one stage can report several.

Startup continues with independent work after an error. For example, the router can start even if the PARAM
server failed.

The reference flight profiles leave confirmation to the ground. After checking the node, write
`boot_confirmed` in table 32. With `CONFIG_KFSW_BOOT_CONFIRM_AT_START=y`, a trial can confirm itself only
after health reaches runtime and startup has recorded zero failures. Golden never confirms slot0.

## State and concurrency

| State | Kept in and protected by |
| --- | --- |
| Storage readiness | Platform storage mutex |
| Parameter values | Each component's storage; PARAM validation and callbacks |
| Parameter index | PARAM mutex and bounded static index |
| Persistence workspace | Persistence mutex and PARAM locking |
| Button and LED snapshot | Module mutex |
| CSP routes and interfaces | Communications; initialized once |
| UART/KISS receive state | One context per interface |
| FTP client | One static workspace, serialized by a mutex |
| FTP server | One worker; overlapping requests return busy |
| Events | Bounded RAM ring protected by a short spinlock |

Parameter reads of individual fields do not provide a consistent multi-field snapshot. Use the module's
snapshot API when the fields must agree.

**Warning.** Never reuse or free a packet after passing it to a send call, even if the send fails.

## Time

| API | Use |
| --- | --- |
| `kfsw_time_monotonic_ms()`, `kfsw_time_monotonic_us()` | Elapsed time for deadlines and durations. Resolution depends on the selected Zephyr clock source. |
| CSP clock API | Wall time from the RTC for timestamps. Setting it doesn't change monotonic deadlines. |

## Further reading

- @ref data_flow follows a value, a command, an event and a log line to the ground.
- @ref fault_recovery covers the watchdogs, monitors and recovery paths.
- @ref warm_redundancy describes the proposed SoM D peer link and handoff.
- @ref warm_roles_tests runs the cooperative A/B handoff in software.
- @ref persistence shows what is kept in flash and who owns it.
- @ref services covers the services, storage and parameter formats.
- @ref communications covers packet flow, interfaces and routes.
- @ref development covers changing a dependency and its manifest pin.
- @ref project_status lists known limits and test results.
