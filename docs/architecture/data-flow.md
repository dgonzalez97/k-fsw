# Data flow<!-- {#data_flow} -->

```mermaid
flowchart LR
    subgraph NODE["Flight node"]
        MOD["Module state and snapshot API"]
        PARAM["PARAM tables and registry"]
        CMD["Command service"]
        EVT["Event ring"]
        LOG["Log ring and journal"]
        HK["HK collector and stored samples"]
        ROUTER["CSP router"]
    end
    subgraph GROUND["Ground"]
        GNODE["Ground node shell"]
        BRIDGE["hk-bridge.py"]
        YAMCS["Yamcs"]
    end

    MOD -- "sample callback" --> PARAM
    CMD -- "handler calls the module API" --> MOD
    MOD -- "kfsw_event_emit" --> EVT
    MOD -- "kfsw_log_*" --> LOG
    PARAM --> HK
    PARAM <-- "ports 10 and 12" --> ROUTER
    CMD <-- "port 11" --> ROUTER
    LOG -- "port 16" --> ROUTER
    HK -- "port 14, beacons to 15" --> ROUTER
    ROUTER <--> GNODE
    ROUTER --> BRIDGE
    BRIDGE -- "UDP 10015" --> YAMCS
```

| Path | Transport |
| --- | --- |
| Within a node | Function calls between modules and services |
| Between nodes | CSP requests to the port of each service |
| Ground bridge to Yamcs | Housekeeping samples over UDP |

## A parameter

| Read | Path |
| --- | --- |
| `param get temp_mcu_mc` | Runs the local `.sample` callback and prints the value |
| `param get 2 temp_mcu_mc` | Sends a libparam request to port 10 of node 2, which runs the same callback and replies |

1. The module keeps its state under its own lock.
2. A status call such as `kfsw_temp_example_get()` copies it out.
3. The `.sample` callback of a read-only entry calls the status function, so
   every read gets a current copy.
4. The application passes the table to `kfsw_param_init()` at startup.

Port 12 serves the descriptors, so a ground node can list unknown tables.

A scalar write is validated, then passes any fallible `.apply`, then changes
RAM. `.changed` runs after a successful update. See @ref services for the write
modes and persistence.

## Housekeeping

1. List the `node:table:offset` references with `hk define` or the
   `hk_define` command. `CONFIG_KFSW_HK_PERSISTENCE` saves the definition.
2. At each interval, the collector reads the values through PARAM.
3. `hk store` keeps samples in a ring file in flash.
4. The ground retrieves them on port 14 at the next pass. With a beacon
   interval set, the node also sends the report to port 15.

`tools/ground/hk-bridge.py` reads CSP over KISS from a serial device, a Linux
node's pseudo-terminal or the radio. It forwards each sample unchanged to Yamcs
on UDP port 10015. Yamcs decodes it with the mission database that
`hk-report.py` generates. @ref ground has the commands.

## A command

| Caller | Example |
| --- | --- |
| Ground node, through port 11 | `event tail 2 0` |
| The node's own console | `event tail 0` |

Both run the same handler.

A service or module defines the handler and the application registers it in
`command_sets[]` (`app/src/main.c`). The handler checks its arguments, calls the
module's public API and returns a status with a short `key=value` detail. Every
dispatch is recorded as an event.

## An event

Read the event ring with `event_stats` and `event_tail`, locally or over
port 11. A gap in the sequence numbers shows overwritten records. A reset clears
the ring.

`kfsw_event_emit()` writes each record with its source, ID, severity, monotonic
time stamp, sequence number and a small big-endian payload. It is safe from an
interrupt handler.

With `CONFIG_KFSW_JOURNAL`, flash keeps boot reports and events of
`CONFIG_KFSW_JOURNAL_MIN_SEVERITY` and above (default 1, warning) from all
twelve event sources. `journal remote` reads them over port 16.

## A log line

`kfsw_log_info()` and its siblings print to the console and keep the line in a
RAM history. `log remote <node>` reads that history over port 16. Markers such
as `@BOOT` and `@READY` are log lines.

## What is not on this path

A node pushes only beacons. The ground requests parameters, HK, events and logs.
Out of contact, a node keeps collecting HK and the ground reads what the rings
still hold at the next pass.
