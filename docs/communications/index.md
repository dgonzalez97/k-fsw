# CSP and links<!-- {#communications} -->

## CSP in K-FSW

[CubeSat Space Protocol](https://github.com/libcsp/libcsp) connects K-FSW nodes over
UART, radio and CAN. Check a link with `csp ping 2`, `csp routes` and
`csp interfaces`.

Remote parameters, FTP and the other network services need `CONFIG_KFSW_CSP=y`. Local
parameters, persistence, logging and the shell work without it.

## Terms

**Node.** One CSP endpoint with a unique address, set by `CONFIG_KFSW_CSP_ADDRESS`.
KFSW-Linux defaults to node 1 and the NUCLEO-L496ZG to node 2.

**Protocol version.** Every node on a link must use the same version. `csp info`
prints `protocol: CSP vN`.

| Version | Selected by | Header | Address bits | Nodes | Broadcast |
| --- | --- | --- | --- | --- | --- |
| CSP 2 | Default | 6 bytes | 14 | 1 to 16382 | 16383 |
| CSP 1 | `config/profiles/csp-v1.conf` (`CONFIG_KFSW_CSP_VERSION_1=y`) | 4 bytes | 5 | 1 to 30 | 31 |

An address outside the range stops the build.

CSP 1 has less test coverage than CSP 2.

- **Tested.** Two-node exchange, remote PARAM, multi-KISS, firmware upload
  through FWU lite and FTP over clean and lossy pseudo-terminal links, and
  NUCLEO builds with and without CAN.
- **Untested.** Physical CAN, RF, bootloader swaps, rollback and confirmation.
  K-FSW uses libcsp 2.x in CSP 1 mode. Byte compatibility with a real libcsp 1.x
  node is untested.

**Port.** One service on a node, such as file transfer on port 9.

| Port | Service | Option |
| --- | --- | --- |
| 0 | CSP management (CMP), which answers `csp ident` and `csp ifstat` | libcsp |
| 1 | Ping | libcsp |
| 8 | Remote shell execution | `KFSW_REMEXEC_CSP_PORT` |
| 9 | File transfer | `KFSW_FTP_CSP_PORT` |
| 10 | libparam values | `KFSW_PARAM_PORT` |
| 11 | Commands | `KFSW_COMMAND_CSP_PORT` |
| 12 | libparam descriptors | `KFSW_PARAM_LIST_PORT` |
| 13 | FWU lite uploads | `KFSW_FWU_LITE_CSP_PORT` |
| 14 | Housekeeping | `KFSW_HK_CSP_PORT` |
| 15 | Housekeeping beacons are sent to it; nothing on a node binds it | `KFSW_HK_BEACON_PORT` |
| 16 | Remote log (log history and journal) | `KFSW_LOG_REMOTE_PORT` |

- Both ends of a link must use the same port numbers.
- Every node serves ports 0 and 1. libcsp's ports 2 to 6 are not served.
- A ping sent from ports 0 to 6 gets no answer.
- Port 7 is the warm peer link (`CONFIG_KFSW_WARM_CSP_PORT`) when that is built.
- A new service takes 17 or above. `app/Kconfig` sets `CSP_PORT_MAX_BIND` to 32.
- Outgoing source ports are `CSP_PORT_MAX_BIND + 1 + i` for each of `CSP_CONN_MAX`
  connections. The six-bit limit is 63.

**Packet.** A CSP header and a payload, from a fixed buffer pool.

**Connection.** State for one request and reply or one RDP exchange, from a fixed pool.

**Interface.** A named link such as CAN, KISS or loopback, with an address and
counters. Each KISS interface has its own UART.

**Route.** Maps an address prefix to an interface and an optional next hop.
`CONFIG_KFSW_CSP_ROUTE_TABLE` sets the routes.

| Table | Result |
| --- | --- |
| `0/0 KISS` | Linux, NUCLEO and Pico W images send other traffic over the serial link |
| Empty | Loads `0/0 LOOP`. Nodes on a connected subnet can still exchange traffic |

Check interface counters and ping in both directions before accepting a link.
`kfsw_csp_route_lookup()` returns the effective route and reports multiple matches.

See the libcsp
[basic architecture](https://github.com/libcsp/libcsp/blob/develop/doc/basic.md),
[protocol stack](https://github.com/libcsp/libcsp/blob/develop/doc/protocolstack.md)
and [topology](https://github.com/libcsp/libcsp/blob/develop/doc/topology.md)
documents.

## Radio encryption

The radio module encrypts only the KISS interface named by
`KFSW_RADIO_UHF_CRYPTO_INTERFACE` (`KISS` by default).

1. Put the same 16-byte HMAC key on each build host at
   `CONFIG_KFSW_CSP_HMAC_KEY_FILE`, `~/.config/kfsw/csp-hmac.key` by default.
   Generate it with `head -c 16 /dev/urandom`. The profile turns on HMAC signing
   and the build fails without the file.
2. Add `config/profiles/radio-crypto.conf` to both builds. On the NUCLEO, also
   add `nucleo-radio-crypto.overlay` for its hardware RNG.
3. Set `KFSW_RADIO_UHF_CRYPTO_PARTNER` on each node to the other's address.
   Crypto builds reject an unset partner (0) or the local node address.
4. Generate a 256-bit radio key with `openssl rand -hex 32`.
5. On each node's console, write the same key and check it was accepted:

   ```text
   param set uhf_key_hex <64 hex digits>
   param get uhf_crypto_error
   ```

6. Run `comms uhf connect`, then `comms uhf status`.

The key reads back empty and can't be written from another node. Radio settings are
saved outside the FTP directory.

| Parameter | Effect |
| --- | --- |
| `uhf_encrypt_enable` | Turns protection on or off |
| `uhf_encrypt_tx` | Encrypts TX, default 1 |
| `uhf_encrypt_rx` | Requires encrypted RX, default 1. Plaintext is rejected, and a missing key or session blocks traffic |

- AES-256-GCM with a 16-byte tag protects the payload and authenticates the CSP
  header.
- Replayed frames are rejected, also after a reset. A replayed handshake can interrupt a
  session but can't restore an old key.
- A node that can't read its partner asks for a new session at most once a second.
  `comms uhf connect` asks at once.
- With the default 256-byte buffer and CRC32, an encrypted packet carries up to
  220 bytes of data.

## Routing and interfaces

One router thread handles every packet.

```mermaid
flowchart LR
    SERVICES["Services on their ports"]
    ROUTER["Router thread: csp_route_work"]
    TABLE["Route table: KFSW_CSP_ROUTE_TABLE"]
    LOOP["LOOP: the node's own address"]
    CODEC["Radio codec, optional"]
    KISS["KISS interface, one per UART"]
    CAN["CAN interface, CFP"]
    UART["UART: USART3, or a PTY on Linux"]
    CANHW["CAN controller, or SocketCAN on Linux"]
    PEERS["Other nodes"]

    SERVICES <--> ROUTER
    ROUTER -- "no connected subnet" --> TABLE
    ROUTER <--> LOOP
    ROUTER <-.-> CODEC
    CODEC <-.-> KISS
    ROUTER <--> KISS
    ROUTER <--> CAN
    KISS <--> UART
    CAN <--> CANHW
    UART <--> PEERS
    CANHW <--> PEERS
```

The router selects a route in this order:

1. `LOOP` for the node's own address.
2. A connected subnet.
3. The longest matching static prefix. Equal matches can both carry traffic.
4. A default interface.

The static table is fixed once the router starts. There is no route discovery
or automatic failover.

`kfsw_csp_init()` (`kfsw-comms/src/csp.c`) runs once:

1. Sets the hostname, model, revision and address, and calls `csp_init()`.
2. Opens every UART under a `kfsw,csp-kiss-uarts` devicetree node, or the single
   `kfsw,csp-uart`, as a KISS interface (`src/uart.c`).
3. Opens the `kfsw,csp-can` controller as a CAN interface (`src/can.c`).
4. Gives the loopback interface the node's address.
5. Checks and loads the route table, and binds the ping handler.

Services bind their ports after it returns. `kfsw_csp_start()` starts the router
thread (`kfsw_csp_router_thread`, calling `csp_route_work()`).

| Startup case | Behavior |
| --- | --- |
| One link fails | The node logs an error, counts it against readiness and runs on the others. Routes naming that link are left out, so a wider route such as `0/0` applies if present |
| No link opens | CSP does not start |
| Flight | Tries to apply stored routes before starting the PARAM server |
| Golden | Keeps the routes loaded by `kfsw_csp_init()` |
| Stored flight table rejected | Logs an error and restores the compiled routes |
| Stored table names only failed links | Kept for the next boot. The compiled routes apply until then |
| Failed restore or PARAM startup | Counts against readiness. The node still tries to start the router |

**Radio codec.** Needs `CONFIG_KFSW_RADIO_UHF_CRYPTO`. Its own thread decrypts received
packets (`kfsw-comms/src/uart_codec.c`).

**Addresses.** A node that forwards between two interfaces needs a separate subnet on
each. libcsp does not forward a packet back into the subnet it came from.

**Linux.** A KISS UART is a native_sim pseudo-terminal. A CAN interface is a SocketCAN
device chosen with `--can-if`, `vcan0` for tests or `can0` for an adapter.

## Interrupt UART transport

| `CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT` | TX | RX |
| --- | --- | --- |
| `n` | Polled, without whole-frame queues | The interrupt handler drains the FIFO and feeds libcsp's KISS decoder, as in the legacy transport |
| `y` | Whole frames admitted to a queue in kfsw-comms and sent by interrupt | The interrupt schedules a worker, which reads and decodes |

With `n`, the UART link test and its raw RX and hardware-error diagnostics are
unavailable. Native PTYs keep libcsp's polling backend and ignore the limits below.

**These defaults are provisional.** Measure them at the intended baud rate and load
before a mission.

| Kconfig suffix (`KFSW_CSP_UART_`) | Default | Meaning |
| --- | --- | --- |
| `TX_QUEUE_DEPTH` | 4 frames | Includes the active frame, per link |
| `TX_CALLER_WAIT_MS` | 5 ms | Maximum blocking on the encoder lock |
| `TX_SLOT_WAIT_MS` | 200 ms | Maximum wait of a local sender for a free frame when the queue is full |
| `TX_DEADLINE_MS` | 1000 ms | Admission through final wire completion, including queue time |
| `RX_BATCH_SIZE` | 256 bytes | Static deferred RX storage and maximum reads per work invocation |
| `RX_ISR_BUDGET_US` | 100 us | RX notification target, excluding simultaneous TX service |
| `THROUGHPUT_TOLERANCE_PERCENT` | 5% | Maximum sustained goodput regression against the prior transport |

**TX admission**

- Every link has its own queue, encoder lock and deadline timer.
- A successful send means the whole frame was admitted and the CSP packet released. On
  failure the caller keeps the packet.
- With a full queue, a local sender waits for a free frame. Forwarded packets and ping
  replies are rejected at once and count in `rejected`.
- Lock waits include tick rounding and scheduler latency.

**TX completion**

- A frame completes when `uart_irq_tx_complete()` reports hardware idle.
- PL011 runs the callback synchronously from `uart_irq_tx_enable()`. The transport calls
  it without the queue spinlock and disables TX after one callback.
- The deadline timer retries FIFO service at a **PROVISIONAL 1 ms** interval, rounded up
  to a kernel tick.
- STM32 uses its hardware TC interrupt without timed TX retries.

**TX failure**

- A FIFO or completion error, or a missed deadline, fails every admitted frame on that
  link and disables its TX until reboot. Other links keep operating.
- `csp_kiss_tx_stopped` in table 4 counts the stopped links. CSP liveness raises one
  health event for each.
- There is no automatic retry, because a partly sent frame cannot be purged.
- The timer is independent of the system workqueue.

**RX**

- The interrupt masks RX and schedules work. It does not read the FIFO.
- The worker reads with `uart_poll_in()` and decodes in thread context. A full batch
  reschedules with RX masked. An empty poll reenables interrupts.
- The device must support interrupt TX and polling RX. An unsupported or failed poll
  leaves RX masked until reboot and records the error.
- A shallow FIFO can overrun if worker latency exceeds the byte interval. Measure this at
  the intended baud and load.

**Counters in `comms uart info`**

| Field | Meaning |
| --- | --- |
| TX `admitted`, `completed`, `failed` | Transport outcomes, independent of libcsp's send result |
| TX `rejected` | Admission refusals, independent of CSP error propagation |
| TX `last_error` | Negative errno of the last asynchronous failure |
| `txerr` | CSP interface errors plus asynchronous failed frames |
| RX `last_error` | Fatal polling error |
| `irq_max_us`, `irq_over_budget` | RX notification time, excluding TX service and their own final accounting |
| `rx_passes` | Deferred RX batches on this backend |

Use TX `completed` to confirm wire completion. Counters wrap at 32 bits and snapshots
are not transactional.

**Board verification**

Status is **NOT RUN**. Native unit tests give no hardware acceptance or throughput
result. Run these checks on a dedicated UART link.

1. Record `comms uart info` before and after bidirectional `comms uart test`,
   the existing UART/KISS functional smoke test, maximum escaped frames, queue
   overload, and a disconnected or stalled transmitter.
2. Confirm no partial-frame admission, continued RX after load, bounded ISR
   timing, and visible timeout/error counters.
3. Compare sustained goodput with the prior transport at the same baud, payload
   size, escaping, routes and offered load. The provisional acceptance threshold
   is a regression of at most 5%.
4. Include worker scheduling stress and hardware FIFO overrun counters.

## Packet path

Run `param get 2 log_level`. CSP uses the address to reach node 2 and
the port to reach its parameter service.

![The default route sends a parameter request over KISS and UART to port 10 on node 2.](../media/param-packet.svg)

## RDP

RDP adds acknowledgements, retransmission, ordering and flow control to CSP datagrams.

![The FTP client retries a lost data packet. The server acknowledges the retry and returns a CRC.](../media/rdp.svg)

RDP handles the retries. FTP adds offsets, sizes, a file CRC and a temporary file. See
the
[libcsp RDP section](https://github.com/libcsp/libcsp/blob/develop/doc/protocolstack.md#rdp).

## Packet buffers

libcsp uses a preallocated pool.

- Free a received packet, or pass it to a send or reply call.
- Never free or reuse a packet passed to a send call, even after a failure. Build a new
  packet to retry.
- With a full pool or queue, the allocation fails or the packet is dropped and counted.

## Counters

`csp interfaces` and `comms uart info` show what each link carried since boot.
`csp counters` shows libcsp's error counters:

| Counter | Raised when |
| --- | --- |
| `buffer_out` | No packet buffer was free |
| `conn_out` | No connection slot was free |
| `conn_ovf` | A full connection queue dropped a packet |
| `conn_noroute` | A packet had no route to its destination |
| `invalid_reply` | A reply matched no open connection |
| `last_error` | Code of the last libcsp error |
| `last_can_error` | Code of the last CAN framing error |

The counters are 8-bit, wrap at 255 and are updated without locking. Run
`csp counters clear` before a measurement. Table 4 carries the same values for the
ground.

Two table 4 parameters set tracing. They apply at once and are lost at reset.

| Parameter | Values | Shell command |
| --- | --- | --- |
| `csp_packet_trace` | 0 off, 1 on | `csp debug` |
| `csp_rdp_trace` | 0 off, 1 errors, 2 with the protocol | `csp rdp` |

## Remote interface counters

Run `csp ifstat 2 KISS` to read packet, byte, error, drop and interrupt counts of a
named interface on node 2.

- The query has a one-second timeout. An unknown interface name also times out.
- Counts can wrap and change while read. The query itself adds traffic.

## Capturing traffic

@ref csp_capture shows how to record KISS packets,
read a PCAP file and stream a live link to Wireshark.

## Echo throughput and RTT

```bash
./tools/kfsw-linux csp perf --device /dev/pts/7 --dest-addr 1 \
  --packet-size 64 --tx-rate 640 --duration 10 --reply-timeout 1 --json
```

Put `perf` before its options. Exit status 2 means packets were lost. The JSON has
replies, loss, duplicates, reordered and late replies, and RTT.

- The source address defaults to 30 (`--src-addr`) and must be unused. The baud rate
  defaults to 115200.
- The offered rate is CSP bytes per second, including the CSP header and checksum and
  excluding KISS framing.
- The TX rate uses the sending window. RX rates include the final drain, whose duration is
  `elapsed_seconds`.
- Packets above 64 bytes must fit the node's CSP buffers.
- `--reply-size` is for a separate CSP 1 echo server.

Use a real link to measure capacity. The bench fixture is in
`tests/hil/diagnostics/README.md`.

## Discovery

```bash
./tools/kfsw-linux csp --device /dev/pts/7 discover --nodes 1,2 --output nodes.jsonl
./tools/kfsw-linux csp --device /dev/pts/7 --source 100 discover --range 1:16 --budget-ms 5000
```

`discover` pings each node and asks for its identity. Give a list or an inclusive range
of up to 64 unicast addresses.

| Result | Meaning |
| --- | --- |
| `identified` | Valid identity received |
| `reachable` | Ping answered without a valid identity |
| `no_reply` | No answer. This is an inventory result |
| `invalid_ping` | The ping reply was invalid |
| `not_queried` | The overall budget expired first |

- `--timeout-ms` bounds each exchange and `--budget-ms` the whole inventory. An
  unfinished inventory exits nonzero.
- Ctrl-C keeps the records written so far, without a completion marker.
- The source address defaults to 16 and must not be among the requested nodes. The
  broadcast address, 16383, is excluded.
- Only nodes reachable through the configured routes appear. Duplicate addresses are not
  detected.

### Log history wire format

`log remote` and `journal remote` use this format (@ref logging). Integers are big
endian. Requests and replies require CSP CRC32C. One request is served per connection.

| Message | Fields, in order |
| --- | --- |
| Request (13 bytes) | version u8 = 2, stream u8 (0 log, 1 journal), minimum severity u8, count u16 (1 to 32), nonce u64 |
| Reply header (10 bytes) | version u8 = 2, type u8, echoed nonce u64 |
| Start, type 0 (35 bytes total) | header, format u8 (0 text, 1 dictionary), first sequence u64, exclusive end sequence u64, overwritten count u64 |
| Message, type 1 (30 to 220 bytes total) | header, sequence u64, uptime_ms u64, module u8, severity u8, flags u8, length u8, up to 190 data bytes |
| Journal event, type 3 (49 to 65 bytes total) | header, sequence u64, boot u64, UTC seconds u64, UTC valid u8, uptime_us u64, source u16, ID u16, severity u8, length u8, payload |
| End, type 2 (13 bytes total) | header, status u8, sent record count u16 |

| Message flag | Meaning |
| --- | --- |
| Bit 0 | Truncated |
| Bit 1 | The data is a cbprintf package instead of text |
| Bit 2 | An IEEE CRC32 of the rendered text follows the package and is not counted in the length |

| End status | Meaning |
| --- | --- |
| 0 | Finished |
| 1 | A requested record was overwritten |
| 2 | No packet buffer for a record |
| 3 | The node does not serve that stream |

An invalid request or an exhausted packet pool ends in a client timeout. The nonce
provides no authentication. Module IDs use `enum kfsw_log_module` from the services API.

## Test topologies

The two-node software test connects two Linux processes through their
simulated UARTs:

![Two Linux nodes exchange KISS frames through socat and two simulated UARTs.](../media/linux-link.svg)

The second node uses `tests/config/linux-node2.conf`. On the NUCLEO bench,
node 2 is the board, connected through USART3 and an FTDI cable.

The multi-interface test runs a router with two links and a node on each:

![The router sends node 10 traffic to KISS_1 and node 11 traffic to KISS_2.](../media/two-links.svg)

## Route table

`csp_route_table` uses the libcsp parser's syntax:

```text
destination[/prefix-length] interface [via], next-entry
10 KISS_1,11 KISS_2 11
```

- The parser accepts up to 99 characters.
- CSP 2 uses 14 address bits and CSP 1 uses 5. CSP 1 rejects prefixes longer
  than `/5`.
- Omitting the prefix matches a single node. `/0` matches every node. Both forms
  work in either version.
- Two entries with the same destination and prefix are both used. They are not
  tried in order.
- `via` is the link-layer next hop. KISS ignores it, but `csp routes` still
  shows it.
- Under CSP 1 the multi-KISS test router uses
  `tests/config/multi-kiss-router-csp1.overlay` for the interfaces' own `/5`
  prefixes.

`CONFIG_KFSW_CSP_ROUTE_TABLE` supplies the default. Ground node files set it with
`KFSW_CSP_ROUTES`. A value saved in flight applies at the next start. A saved empty
string requests the compiled table.

`param get csp_route_table` shows the requested value. `csp routes` shows the active
static routes.

### Trying a flight route change

Keep the previous paths available during the pass. On flight images with
a boot store, the first upgrade accepts a valid saved table. Each later
change gets one trial boot.

![Confirm the route from the ground to keep it. A restart without confirmation restores the previous routes.](../media/route-trial.svg)

1. Stage with `param set <node> csp_route_table "<routes>"`. No PIN is
   needed for staging. Read the value back and run
   `param verify <node> csp_route_table` until the saved value matches.
2. Restart with `csp reboot <node> <pin>`. Check
   `param get <node> csp_routes_trial` for 1 and test the required links.
3. Run `csp routes keep <node> <pin>` to confirm the active trial. Check
   that the trial flag returns to 0. A lost reply can be retried.
   Feeding the ground watchdog does not confirm a route.

The boot store records the trial before activation.

| Case | Result |
| --- | --- |
| Restart without confirmation | Returns to the confirmed table |
| Rollback write fails | The trial stays marked as spent |
| Parameter file lost, cleared or corrupt, or route entry omitted | Keeps the confirmed routes |
| Boot store unreadable | Uses compiled routes and prevents automatic adoption |
| Boot store record damaged | Replaced at that start. The compiled table becomes the confirmed one and the old request is not tried. Stage it again for a new trial |
| A link does not open, confirmed table | The confirmed routes of the other links still load |
| A link does not open, trial table | Returns to the confirmed table. A trial needs all its links |

### Golden recovery routes

Golden always uses its own compiled `CONFIG_KFSW_CSP_ROUTE_TABLE`, and its
`csp_route_table` is read-only. Changing recovery routes requires a new, ground-tested
Golden image.

The dual-link L496 Golden profile sends nodes 3 and 17 over CAN and everything else,
including node 16, over KISS.

Before provisioning, verify traffic in both directions on both links and check
`csp routes`. Entries for links that fail to open are skipped.

### Ground watchdog and route trials

The default ground watchdog timeout is 24 hours. The optional `weekend` profile allows 96
hours between feeds. Append it to both flight and Golden builds. **An unreachable trial
can then last up to four days before a watchdog reset.** Golden entry depends on the
restart budget.

### UART links

With several UARTs, each one is a child of a `kfsw,csp-kiss-uarts` devicetree node.
Interface names have one to nine characters from `[A-Za-z0-9_-]`. Local ground processes
join through `k-ground run` with `--link-listen` or `--link-connect`.

## KISS

KISS frames CSP packets on a UART without guaranteeing delivery or ordering. CSP CRC32
detects corruption, and file transfers use RDP.

- KFSW-Linux uses libcsp's Zephyr USART driver on a native_sim PTY.
- The NUCLEO-L496ZG uses the interrupt UART transport above on USART3.

The reference profiles use 115200 8N1 and the Holybro profiles 57600. See the
[KISS interface](https://github.com/dgonzalez97/kfsw-libcsp/blob/37ff9dfff883f719e2225b96d7c023512b943e85/include/csp/interfaces/csp_if_kiss.h)
in the libcsp fork the build uses.

### UART link test

Run `comms uart test [interface]` to exchange one private KISS frame, command byte
`0x0E`. It uses no CSP route.

**Setup**

- Set `CONFIG_KFSW_CSP_UART_LINK_TEST=y` and `CONFIG_UART_INTERRUPT_DRIVEN=y` at both
  ends. The test is off by default on every target.
- Use polling RX or the whole-frame IRQ transport. The legacy interrupt RX transport
  refuses it with `-ENOTSUP`.
- Use at least 9600 baud, 8N1 and no flow control.
- Software smokes use `tests/config/uart-link-test.conf`.

**Frame**

- kfsw-comms handles the frame before libcsp and the packet codec.
- The decoded body is 60 bytes. It holds magic `KUAR`, version, type, status, flags, an
  8-byte token, both nominal baud fields, a 32-byte pattern and a CRC-32C over the command
  byte and the preceding body.
- The response pattern is the bitwise complement of the request.
- The deadline is 1000 ms with no retries.

**Results**

| Result | Meaning |
| --- | --- |
| PASS | Definitive. This exchange transferred both ways at the reported configuration |
| `BAUD_MISMATCH` | Definitive. The two configurations disagree |
| `NO_RESPONSE` | No response, cause `undetermined` |
| `RX_CORRUPT` | Raw RX activity with a bad pattern, CRC, escape or a hardware framing, parity or overrun error. Baud mismatch is only `suspected` |
| `SELF_ECHO` | The request came back unchanged |

- PASS does not measure oscillator frequency, cable margin, CSP reachability or codec
  operation. Use `csp ping` for reachability.
- Any UART error, malformed control frame or test-buffer drop blocks a clean PASS.
- Run the test from one end at a time. Simultaneous tests both report `NO_RESPONSE`.
- The test reserves that UART's transmitter for at most 1000 ms. CSP transmission on it is
  refused and counted during that time.

| Target | Evidence fields |
| --- | --- |
| Hosted PTY | `evidence=software`, `baud_verification=configured-only` |
| Physical | `evidence=physical`, `baud_verification=nominal` |

`comms uart info` reports raw RX bytes, hardware errors and link-test counts. Errors the
driver cannot report read `unavailable`. The test result prints `rx_bytes`, then
`delta malformed=... drops=...`.

## CAN

CAN uses libcsp's CAN interface on the controller chosen with `kfsw,csp-can`.
The NUCLEO uses CAN1 on PD0/PD1 with an external transceiver. A Linux node uses
a SocketCAN interface.

| CSP version | Framing | Default `CONFIG_KFSW_CSP_CAN_PREFIX_LENGTH` |
| --- | --- | --- |
| CSP 2 | CFP2, the CAN Fragmentation Protocol for 14-bit addresses | 14 |
| CSP 1 | CFP1, 5-bit addresses | 5 |

The fields are the `CFP2_*` and `CFP_*` definitions in
[csp_if_can.h](https://github.com/dgonzalez97/kfsw-libcsp/blob/37ff9dfff883f719e2225b96d7c023512b943e85/include/csp/interfaces/csp_if_can.h).

**Bitrate.** Set `CONFIG_KFSW_CSP_CAN_BITRATE` in the build. The default is 500000 bit/s.
All nodes on the bus must use the same rate.

Before the router starts, `board_can_speed` in table 1 accepts 125000, 250000, 500000,
800000 or 1000000 bit/s. The CSP interface, filters and routes stay registered.

| Case | Result |
| --- | --- |
| libcsp retries the initial start, or the router runs | A change returns `-EBUSY` |
| Write to `board_can_speed` while routing | Refused, even for the current rate |
| `kfsw_can_set_bitrate()` called directly with the current rate | Succeeds without restarting |
| Stopping fails | The rate stays unchanged |
| Setting the rate or starting fails | The driver reports the error and tries to restart at the previous rate |
| That restart also fails | `comms can info` shows `ready: yes`, `started: no` and `bitrate: 0`. Retry a supported rate before routing or restart the node |

Bring up a real SocketCAN adapter.

```bash
sudo bash k-fsw/tests/hil/stm32/nucleo-l496zg/can-up.sh 500000 normal
ip -details -statistics link show can0
```

**Transmit queue.** Check `qlen 1000` or higher before transmitting. The script
sets and verifies `txqueuelen 1000`. For another interface name, configure its
bitrate and set `sudo ip link set dev <interface> txqueuelen 1000`.

**The default queue of 10 can fill during CFP1 firmware uploads and stop CAN TX.** Restart
the ground process to recover. A longer queue reduces this risk. The HIL preflight and CAN
FWU scripts reject queues below 1000.

### Virtual CAN on Linux

Test two Linux nodes without hardware.

```bash
sudo k-fsw/tests/vcan-up.sh
./k-fsw/tests/can-smoke.sh
```

The first command needs root once per host boot. The test links node 2 to the
`kfsw-gnd-can` role at 17, pings both ways, reads remote parameters and checks the
counters. The same images run on a real adapter with `--can-if=can0`.

A virtual bus tests routing, framing and the services. It has no bit timing or transmit
queue limit.

## Shell UART and CSP UART

The NUCLEO has two serial connections:

| Connection | Traffic |
| --- | --- |
| ST-LINK virtual COM port | Shell and logs |
| USART3 PD8/PD9 through a 3.3 V FTDI adapter | CSP over KISS |

Keep them separate. On Linux the shell uses stdin/stdout and CSP a separate PTY.

## UART bench

The UART hardware test connects KFSW-Linux node 1 to NUCLEO-L496ZG node 2
through an FTDI TTL-232R-3V3 on USART3, with the ST-LINK console connected too.
The test:

1. Flashes the board and checks both serial connections.
2. Pings both ways and runs `comms uart test`.
3. Checks storage and transfers 4 KiB and 16 KiB files.
4. Reads a remote parameter and checks the KISS counters.

## Security

**HMAC.** CSP signing and enforcement are off by default.

1. Enable `CONFIG_KFSW_CSP_HMAC` on peers with the same 16-byte key.
2. Verify signed requests.
3. Enable `CONFIG_KFSW_CSP_HMAC_REQUIRE` on the receiver.

- `config/profiles/radio-crypto.conf` enables signing and leaves enforcement off.
- A peer built without HMAC support drops tagged packets.
- Enforcement covers commands, remote execution, file transfer, firmware updates and
  remote parameter changes. Unsigned parameter reads and descriptor requests still work.
- Before upgrading a receiver that already requires HMAC, update any PARAM clients that still
  send unsigned writes.
- The tag covers the payload. The CSP header, including the source node, is outside it.

**PIN.** Reboots, Golden entry, firmware uploads and activations, protected parameter
writes and clock writes need the PIN of the node (`CONFIG_KFSW_NODE_PIN`), from any
sender. **The PIN travels in clear text.** Other commands have no authorization.

**Port 0.** A node drops CMP memory reads and writes, route changes and clock writes. Set
the clock with `csp clock <node> sync <pin>`, and read it back after a failure. Values must
fit the signed 32-bit seconds field and use fewer than one billion nanoseconds.

**Host tools.** Run `tools/host-tools.sh` with Rust installed to build `csp-kiss`,
`csp-iperf` and `csp-ping-server`. Rebuild all three after changing `CARGO_TARGET_DIR`.
`KFSW_HOST_TOOLS=1 tools/ci/robot.sh` builds them before a Robot run.

## Linux ZMQ interface

`config/profiles/linux-zmq.conf` sets `CONFIG_KFSW_CSP_ZMQ=y`, disables KISS and routes
`0/0 ZMQ`. It works only with native_sim on Linux. Install `pkg-config` and the libzmq
development package (`libzmq3-dev` on Debian/Ubuntu).

| Configuration | PROVISIONAL default | Meaning |
| --- | --- | --- |
| `KFSW_CSP_ZMQ_HOST` | `127.0.0.1` | Proxy hostname/IP; bracket IPv6 literals |
| `KFSW_CSP_ZMQ_PROXY_SUB_PORT` | `6000` | Node publishes to the proxy's subscribe endpoint |
| `KFSW_CSP_ZMQ_PROXY_PUB_PORT` | `7000` | Node subscribes to the proxy's publish endpoint |

- Run libcsp's `zmqproxy` with its XSUB endpoint on port 6000 and XPUB endpoint
  on port 7000.
- Each node needs a distinct `KFSW_CSP_ADDRESS` and the same CSP version.
- These TCP links provide no authentication or encryption.
- The interface is always named `ZMQ` in `csp interfaces`, `csp ifstat` and
  `csp_route_table`.
- Saved routes apply after a reboot. Changing endpoints requires a rebuild.
- The polling interval is **PROVISIONAL: 1 ms**, rounded to ticks.

`tests/zmq-smoke.sh` runs two Linux nodes through libcsp's `zmqproxy`. It checks:

- ping and PARAM get/set
- an 8 KiB FTP upload/download with byte verification in both directions
- refusal of a reboot with a wrong PIN
- restoring a saved ZMQ route after restart

`tools/ci/integration.sh` calls it. It prints **ZMQ SMOKE: NOT RUN** without libzmq's
development files or `pkg-config`. Hosted CI lacks libzmq and does not exercise ZMQ.
