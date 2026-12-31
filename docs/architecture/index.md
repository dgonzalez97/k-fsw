# Architecture {#architecture}

[TOC]

## Repositories

`k-fsw` builds the application from four reusable repositories.
It selects features, binds hardware, and orders startup.

| Repository | Contents |
| --- | --- |
| `k-fsw` | Application startup, target configuration, shell adapters, tools, integration tests, docs, and `west.yml` |
| `kfsw-platform` | Time, reset cause, watchdog, retained reset notes, and storage over Zephyr |
| `kfsw-services` | Boot, logging, parameters, persistence, files, commands, events, health, housekeeping, and firmware update |
| `kfsw-comms` | libcsp setup, one router, routes, UART/KISS and CAN interfaces |
| `kfsw-modules` | Device and subsystem clients, including UHF, button/LED, and temperature examples |

Shared code goes in the repository listed above. Shell handlers parse
arguments, call a public API and print the result.

Zephyr supplies the kernel, drivers, filesystem integration, shell, and build
tools. [libcsp](https://github.com/libcsp/libcsp) supplies the network stack;
[libparam](https://github.com/spaceinventor/libparam) supplies the remote
parameter codec. The manifest pins K-FSW forks; each keeps its upstream licence.

## Dependencies

Each repository may call the ones below it and never the ones above. The
arrows point at what a repository is allowed to call; the dashed ones exist
only when the option on the label is enabled.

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

The arrows come from the build, not from a convention. `kfsw-comms` links
`kfsw::platform` and `csp` (`kfsw-comms/CMakeLists.txt`) and its
`zephyr/module.yml` depends on `kfsw-platform` and `libcsp`. `kfsw-services`
links `kfsw::platform` always, `kfsw::comms` only with `CONFIG_KFSW_CSP` and
the libparam codec only with `CONFIG_KFSW_PARAM_CSP`
(`kfsw-services/CMakeLists.txt`). Each module links `kfsw::platform` and
`kfsw::services`; `radio-uhf` adds `kfsw::comms` and mbedTLS for its link
encryption (`kfsw-modules/radio-uhf/CMakeLists.txt`). The application links
all of them (`app/CMakeLists.txt`). Every layer also calls Zephyr directly;
the diagram draws that once.

Two consequences follow. A service never includes a module header, so a
module can be removed by turning its Kconfig option off without touching the
services. And the communications layer never calls the services: PARAM, FTP
and the command server bind their own CSP ports, and the router only delivers
packets to them. None of these layers depends on `k-fsw/app`.

Local parameters and persistence can run with CSP disabled:

```text
CONFIG_KFSW_PARAM=y
CONFIG_KFSW_PARAM_PERSISTENCE=y
CONFIG_KFSW_STORAGE=y
CONFIG_KFSW_PARAM_CSP=n
CONFIG_KFSW_CSP=n
```

FTP needs CSP and storage. The remote parameter adapter needs CSP and the
local parameter core. Kconfig checks these dependencies.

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

Use `west manifest --resolve` to inspect revisions. See @ref targets for
profiles and @ref zephyr_integration for generated configuration.

## Device modules

A module has its own device state, public API and parameter table.
The application selects it and passes its definition set to PARAM.

- `radio-uhf` reports the selected Holybro SiK identity and expected serial
  configuration. The UART/KISS data path is in `kfsw-comms`.
- `button_test` handles debouncing, the press count, the last press time and
  the LED state.
  Table 67 exposes its values. Use `kfsw_button_test_get_status()` for a
  consistent snapshot of all five fields.
- `temperature-sensor-example` reads a configured sensor and publishes
  samples and status in table 51.
- `gpredict` follows a pass on a ground station: it takes the bearings and
  frequencies Gpredict sends over the hamlib protocols, holds or parks the
  antenna when they stop, and reports its state in table 52.

Hardware is selected in devicetree. A module should not select a board
by name or duplicate a router, transport, or service. Board or SoC-specific
platform implementations live in `kfsw-platform/boards/<board>/`, with
board-local configuration and a generic unsupported fallback.

A module owns its shell handlers and its own `*_SHELL` Kconfig option. The
application provides shared command parents whenever any child is enabled;
`comms uhf status` remains available without CSP.

Sensor modules share the platform sensor workqueue by default, separate from
the system workqueue. A module may opt into a private queue through its own
Kconfig option, default off, when measured latency requires isolation. Sensor
I/O stays outside cache locks; readers copy state without touching hardware.
A blocked shared consumer delays other sensors, so sample age and validity
must expose stale readings. Without a sensor backend, no queue is allocated.

## Application startup

A node starts in three stages: the bootloader, the Zephyr init levels, and
`main()`.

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

MCUboot is only there in the MCUboot profiles (@ref firmware_update); on
KFSW-Linux and the plain NUCLEO build the image starts directly. It checks the
signature of the primary slot on every boot, swaps in a trial image when one
is requested, and reverts an unconfirmed trial on the reset after it.

The NUCLEO MCUboot hook counts each primary start after swaps/reverts. At
zero budget or with an invalid primary it validates and runs Golden in place.
A valid trial keeps precedence at zero. Store faults keep a valid primary
running without counting. Linux and plain non-MCUboot builds do not count.

`capture_reset` (`kfsw-services/src/boot.c`, `POST_KERNEL` 51) reads and clears
the hardware reset cause and takes the last-words note from retained RAM.
`load_entry` (`boot_budget.c`, `POST_KERNEL` 52) caches MCUboot entry evidence;
it does not count or select an image. The application starts the stability
timer at readiness and retries a failed start in its reporting loop. Golden
does not refill itself. @ref firmware_update gives the
budget and error paths.

`main()` (`app/src/main.c`) then runs these stages, each only when its
feature is enabled. The diagram is the path with
`CONFIG_KFSW_APP_STARTUP_SUPERVISION`, which is the default when health is
on. Stage names and budgets are in @ref health-guide. The budgets are
provisional.

1. Arm the hardware watchdog and start its keep-alive on the system
   workqueue. This comes first so that a hang in the flash or filesystem
   work below still ends in a reset.
2. Call `kfsw_health_startup_begin()` for the `identity` stage immediately
   after arming. The `health` thread takes the watchdog over.
   `kfsw_platform_watchdog_release()` does not wait: it revokes keep-alive
   ownership under the feed spinlock, so no keep-alive feed happens after
   it returns. Each later stage has a budget. A stage past its budget, a
   failed or unacknowledged takeover, or a missing watchdog latches a
   startup failure and starves the watchdog. Later progress cannot feed it
   again. Without startup supervision this step is skipped, and health
   takes the watchdog over when it starts in step 11.
3. Mount storage, record the boot in the trial diagnostics and mount the
   temporary filesystem if present.
4. Register the parameter tables, restore saved values and count the restart.
5. Initialize device modules and file based operations.
6. Register command definitions.
7. Initialize CSP and its interfaces, apply stored routes and start the
   PARAM server. Start the router, then the remote log, FTP, FWU lite,
   remote execution and command servers.
8. Initialize housekeeping and start its collector and server.
9. Start the resource monitor, image scrub, limits and the ground watchdog.
10. Register the main loop and the optional CSP router probe with health.
11. Apply shell settings, watch the supply, set the native host clock and
    start the journal. With startup supervision this is the `ready` stage.
    `kfsw_health_start()` then checks that stage and begins runtime
    supervision of the registered components. If startup supervision is
    disabled, this is when health takes over watchdog feeding. Check trial
    confirmation policy and start stability tracking where configured.
12. Print `@SERVICES` with the startup error count, then `@BOOT`,
    `@SOURCE` and `@READY`, and enter the loop that reports to health.

The shell prompt can appear before `@READY`, which marks the end of startup.
Check `@SERVICES` as well. In `@SERVICES degraded failures=N`, `N` counts
recorded startup errors. One stage can report several. Read the preceding
log and check `storage info`, `csp info` or the affected service's status.

Startup continues with independent work after an error. For example, the
router can start even if the PARAM server failed. If health latches a
startup failure, later progress cannot clear it. An armed watchdog then
resets the board.

The reference flight profiles leave confirmation to the ground. After
checking the node, write `boot_confirmed` in table 32. With
`CONFIG_KFSW_BOOT_CONFIRM_AT_START=y`, a trial can confirm itself only
after health reaches runtime and startup has recorded zero failures.
Golden never confirms slot0.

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

Parameter reads of individual fields do not provide a consistent multi-field
snapshot. Use the module's snapshot API when the fields must agree.

After passing a packet to a send call, don't reuse or free it, even if the
send fails.

## Time

`kfsw_time_monotonic_ms()` and `kfsw_time_monotonic_us()` return elapsed
time for deadlines and durations. Resolution depends on the selected Zephyr
clock source.

The CSP clock API gives wall time from the RTC for timestamps. Setting it
doesn't change monotonic deadlines.

## Further reading

- @ref data_flow follows a value, a command, an event and a log line to the
  ground.
- @ref fault_recovery puts the watchdogs, monitors and recovery paths on one
  page.
- @ref warm_redundancy compares peer links and describes the proposed SoM D
  handoff policy and its unresolved safety decisions.
- @ref warm_roles_tests describes the cooperative A/B software fixtures and
  configurable watchdog window schedule.
- @ref persistence shows what is kept in flash and who owns it.
- @ref cfs_concept_map maps K-FSW to cFS.
- @ref services covers the services, storage and parameter formats.
- @ref communications covers packet flow, interfaces and routes.
- @ref development covers changing a dependency and its manifest pin.
- @ref project_status lists known limits and test results.
