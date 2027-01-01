# CSP and links<!-- {#communications} -->

<!-- [TOC] -->

## CSP in K-FSW

[CubeSat Space Protocol](https://github.com/libcsp/libcsp) provides node
addresses, ports, routing and packet transport. `kfsw-comms` sets up libcsp,
the interfaces, the routes and the router.

CSP is optional. With `CONFIG_KFSW_CSP=n`, local parameters, persistence,
logging and the shell still work; remote parameters, FTP and the other network
services need it.

## Terms

**Node.** One CSP endpoint: a flight computer, a subsystem, a process or a
ground tool. Its address is set by `CONFIG_KFSW_CSP_ADDRESS`. KFSW-Linux is
node 1 by default and the NUCLEO-L496ZG node 2. Every node on a network needs
its own address.

**Protocol version.** K-FSW uses CSP 2 by default: a six-byte header and
14-bit addresses, so nodes 1 to 16382, with 16383 as broadcast. Adding
`config/profiles/csp-v1.conf` (`CONFIG_KFSW_CSP_VERSION_1=y`) selects CSP 1
for talking to older CSP 1 systems: a four-byte header and 5-bit addresses,
so nodes 1 to 30, with 31 as broadcast. Every node on a link must use the same
version. An address the selected version cannot carry stops the build. `csp
info` prints the version in use as `protocol: CSP vN`.

CSP 1 is less exercised than CSP 2. The tests cover a two-node exchange,
remote PARAM, multi-KISS, and firmware upload through FWU lite and FTP over
clean and lossy pseudo-terminal links, plus NUCLEO builds with and without
CAN. They do not cover physical CAN, RF, bootloader swaps, rollback or
confirmation. This is libcsp 2.x in its CSP 1 mode; byte compatibility with a
real libcsp 1.x node is untested.

**Port.** A service on a node: "node 2, port 9" is the file transfer service on
node 2.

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

Every node serves ports 0 and 1; libcsp's ports 2 to 6 are not served. A ping
sent from one of these ports, 0 to 6, gets no answer: the answer would itself be
a request, and one packet could go back and forth for ever. Both
ends of a link must use the same port numbers. libcsp binds 16 ports by
default, which the service block 8 to 16 already fills, so `app/Kconfig` raises
`CSP_PORT_MAX_BIND` to 32. A new service takes 17 or above. Port 7 is the
warm peer link (`CONFIG_KFSW_WARM_CSP_PORT`) when that is built. Both
CSP 1 and CSP 2 carry a six bit port, and libcsp places an outgoing source port
at `CSP_PORT_MAX_BIND + 1 + i` for each of `CSP_CONN_MAX` connections, so 32
keeps those inside 63.

**Packet.** A CSP header (addresses, ports and flags such as CRC32 or RDP) and
a payload. Packets come from a fixed buffer pool and stay datagrams, also with
RDP.

**Connection.** libcsp state for a request and reply or an RDP exchange,
taken from a fixed pool.

**Interface.** Carries packets over a link such as CAN, KISS or loopback, with
an address and counters. Each KISS interface has its own UART, name, address
and framing state.

**Route.** Maps an address prefix to an interface and, optionally, a next hop.
The router checks local destinations and connected subnets before looking
for the longest matching static prefix. A default interface is the last
resort. Use `kfsw_csp_route_lookup()` to inspect the effective route and
check whether more than one interface can carry the packet.

A composition names its routes with `CONFIG_KFSW_CSP_ROUTE_TABLE`. The Linux,
NUCLEO and Pico W images use `0/0 KISS` to send other traffic over the
serial link. An empty table loads `0/0 LOOP`. Nodes on a connected subnet
can still exchange traffic. Check interface counters and ping in both
directions before accepting a link.

More detail is in the libcsp
[basic architecture](https://github.com/libcsp/libcsp/blob/develop/doc/basic.md),
[protocol stack](https://github.com/libcsp/libcsp/blob/develop/doc/protocolstack.md)
and [topology](https://github.com/libcsp/libcsp/blob/develop/doc/topology.md)
documents.

## Radio encryption

The radio module protects the KISS interface named by
`KFSW_RADIO_UHF_CRYPTO_INTERFACE` (`KISS` by default). To set up an encrypted
link:

1. Put the same 16-byte HMAC key on each build host at
   `CONFIG_KFSW_CSP_HMAC_KEY_FILE`, `~/.config/kfsw/csp-hmac.key` by default,
   for example with `head -c 16 /dev/urandom`. The profile turns on HMAC
   signing and the build fails without the file.
2. Add `config/profiles/radio-crypto.conf` to both builds. On the NUCLEO, add
   `nucleo-radio-crypto.overlay` as well, for its hardware RNG.
3. Set `KFSW_RADIO_UHF_CRYPTO_PARTNER` on each node to the other's address.
   Crypto builds reject an unset partner (0) or the local node address.
4. Generate a 256-bit radio key with `openssl rand -hex 32`.
5. On each node's console, write the same key and check it was accepted:

   ```text
   param set uhf_key_hex <64 hex digits>
   param get uhf_crypto_error
   ```

6. Run `comms uhf connect`, then `comms uhf status`.

The key reads back empty and can't be written from another node. Radio
settings are saved outside the FTP directory.

`uhf_encrypt_enable` turns protection on or off, and `uhf_encrypt_tx` and
`uhf_encrypt_rx` select the directions; both default to 1. With RX enabled,
plaintext is rejected, and a missing key or session blocks traffic.

The link uses AES-256-GCM with a 16-byte tag, and the CSP header is
authenticated too. Sessions and sequence numbers reject replayed frames, also
after a reset. A replayed handshake can interrupt a session but can't restore
an old key. A node that can't read its partner's packets asks for a new session
itself, at most once a second, and `comms uhf connect` asks at once. With the default 256-byte
buffer and CRC32, an encrypted packet carries up to 220 bytes of data. Other
interfaces are not encrypted.

## Routing and interfaces

Every packet a node sends or receives goes through one router thread. The
services never touch a link: they bind a port, and the router decides which
interface carries the packet.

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

`kfsw_csp_init()` (`kfsw-comms/src/csp.c`) builds this once. It sets the
hostname, model, revision and address, calls `csp_init()`, opens every UART
under a `kfsw,csp-kiss-uarts` devicetree node, or the single UART chosen as
`kfsw,csp-uart`, as a KISS interface (`src/uart.c`), opens the controller
chosen by `kfsw,csp-can` as a CAN interface (`src/can.c`), gives the loopback
interface the node's address, then checks and loads the route table, and
binds the ping handler. Services bind their ports after it returns. The router
thread (`kfsw_csp_router_thread`, calling `csp_route_work()`) starts in
`kfsw_csp_start()`. Every link is opened on its own.
When one fails, the node logs an error, counts it against readiness and runs on
the others. Route entries that name the failed link are left out, so their
destinations use a wider route if the table has one, such as `0/0`. CSP does not
start when no link opened. Flight tries to apply stored routes before starting
the PARAM server. Golden keeps the routes loaded by `kfsw_csp_init()`.
If the stored flight table is rejected, the node logs an
error and restores the compiled routes. A stored table that only names failed
links is kept for the next boot, and the compiled routes apply until then. A failed restore or PARAM startup
counts against readiness. The node still tries to start the router.

Packets for the node's own address use `LOOP`. For other destinations the
router checks connected subnets, then the longest matching static prefix,
then default interfaces. Equal static matches can both carry traffic.
The static table is fixed once the router starts. There is no route
discovery or automatic failover.

The radio codec is only there with `CONFIG_KFSW_RADIO_UHF_CRYPTO`. It sits
between the router and one named KISS interface: received packets go through
its own thread to be decrypted before the router sees them
(`kfsw-comms/src/uart_codec.c`), and outgoing ones are encrypted before KISS
frames them.

Addresses belong to nodes, not to interfaces, with one exception. When a node
forwards between two interfaces, each interface needs its own subnet, because
libcsp does not forward a packet back into the subnet it came from. The
multi-interface test below shows the layout.

On Linux the same code runs against host devices. A KISS UART is a native_sim
pseudo-terminal, and a CAN interface is a SocketCAN device named at run time
with `--can-if`, `vcan0` for tests or `can0` for an adapter. Two Linux
nodes talk through a PTY pair, a virtual CAN bus or, with the optional ZMQ
interface, a proxy.

## Interrupt UART transport

With `CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT=n`, CSP TX remains polled without
whole-frame queues. RX drains the UART FIFO and feeds libcsp's KISS decoder
in the interrupt handler, preserving the legacy transport behaviour. The
private UART link test and its raw RX and hardware-error diagnostics are
unavailable on this path.

`CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT` enables whole-frame TX admission in
kfsw-comms. The caller encodes one KISS frame into static storage, including
the same CRC and escaping as libcsp. A successful send means the complete
frame was admitted, and the CSP packet is released. Admission failure keeps
packet ownership with the caller. No UART byte is polled out by that caller.
The UART callback fills the hardware FIFO using the count returned by
`uart_fifo_fill()`. A frame completes only when `uart_irq_tx_complete()`
reports hardware idle; filling the FIFO is not completion.

PL011 calls the callback synchronously from `uart_irq_tx_enable()` until TX
is disabled. The transport calls that API without its queue spinlock held and
disables TX after one callback. The deadline timer retries FIFO service and
completion checks at a **PROVISIONAL 1 ms** interval (rounded up to a kernel tick), with
interrupts enabled between callbacks. The caller returns after that first
bounded service pass even if the shifter stays busy. STM32 continues to use
its hardware TC interrupt without timed TX retries.

Every link has its own queue, encoder lock and deadline timer. A full queue
rejects the entire frame. An error from the TX FIFO or completion API, or a
missed deadline, fails every admitted frame on that link and disables its TX
until reboot. `csp_kiss_tx_stopped` in table 4 counts the links in that state,
and CSP liveness raises one health event for each. The portable Zephyr interrupt
API cannot abort or purge a
partially transmitted frame, so automatic retries could join two frames on
the wire. Other links keep operating. The timer runs independently of the
system workqueue, so a stalled RX worker does not hold TX resources forever.

RX interrupts mask RX and schedule system work. The ISR deliberately does not
sample `uart_irq_rx_ready()` or read the FIFO: Zephyr requires an uninterrupted
drain to a short read after that readiness check, with no portable upper bound
under sustained input. Instead the worker drains through `uart_poll_in()`,
which is defined in thread context. KISS parsing runs there too. A full byte
batch resubmits work with RX still masked; an empty poll reenables interrupts.
The device must support interrupt TX and polling RX. An unsupported or failed
poll leaves RX masked until reboot and records the error.

This trades ISR duration for worker scheduling latency. Hardware retains RX
bytes while work is pending; a shallow FIFO can overrun if worker latency
exceeds the byte interval. Board verification must measure this at the intended
baud and concurrent system load. Native PTY compositions keep libcsp's polling
backend and are unaffected by these interrupt-transport limits.

These defaults are provisional. Measure them at the intended baud rate and
load before approving them for a mission.

| Kconfig suffix (`KFSW_CSP_UART_`) | Default | Meaning |
| --- | --- | --- |
| `TX_QUEUE_DEPTH` | 4 frames | Includes the active frame, per link |
| `TX_CALLER_WAIT_MS` | 5 ms | Maximum blocking on the encoder lock |
| `TX_SLOT_WAIT_MS` | 200 ms | Maximum wait of a local sender for a free frame when the queue is full |
| `TX_DEADLINE_MS` | 1000 ms | Admission through final wire completion, including queue time |
| `RX_BATCH_SIZE` | 256 bytes | Static deferred RX storage and maximum reads per work invocation |
| `RX_ISR_BUDGET_US` | 100 us | RX notification target, excluding simultaneous TX service |
| `THROUGHPUT_TOLERANCE_PERCENT` | 5% | Maximum sustained goodput regression against the prior transport |

`comms uart info` reports TX `admitted`, `completed`, `rejected`, `failed`,
and `last_error` (negative errno for the last asynchronous failure). These
counters report transport outcomes independently of libcsp's send result.
`txerr` includes CSP interface errors plus asynchronous failed frames;
`rejected` reports admission refusals independently of CSP error propagation. CSP's TX
packet counter alone does not establish wire completion. RX `last_error`
identifies a fatal polling error; `irq_max_us` and `irq_over_budget` measure
RX notification time. These timing measurements exclude TX service and their
own final accounting. `rx_passes` counts deferred RX batches on this backend.
Counters wrap at 32 bits and diagnostic snapshots are not transactional.
Encoder lock waits use Zephyr timeouts, including tick rounding and scheduler
latency. The lock is held for the encoding of one frame, so a sender that
interrupts another one, such as the router with a reply, waits for it instead
of losing its packet.

An answer of many packets, such as a log read, is produced faster than the UART
sends it, so a local sender waits for a free frame instead of losing the rest of
the answer. The CSP router never waits for a free frame: forwarded packets and ping replies are
rejected at once when the queue is full, and count in `rejected`.

Board verification has **NOT RUN** for this change. With the existing dedicated
UART wiring, record `comms uart info` before and after bidirectional
`comms uart test`, the existing UART/KISS functional smoke test, maximum
escaped frames, queue overload, and a disconnected or stalled transmitter.
Confirm no partial-frame admission, continued RX after load, bounded ISR timing,
and visible timeout/error counters. Compare sustained goodput with the prior
transport at the same baud, payload size, escaping, routes and offered load;
the provisional acceptance threshold is a regression of at most 5%. Include
worker scheduling stress and hardware FIFO overrun counters. No hardware
acceptance or throughput claim follows from native unit tests.

## Packet path

```text
get parameter "log_level"
        |
destination node 2, port 10
        |
libcsp: header and payload
        |
route table: 0/0 -> KISS
        |
KISS interface
        |
UART
```

On receive, the router hands the packet to the service bound to its port.
Services never read UART bytes.

## RDP

RDP is libcsp's reliable datagram transport: connection setup, a window,
acknowledgements, retransmission, reordering and flow control. Data still moves
as CSP datagrams; it is not TCP.

```text
FTP client                          FTP server
connect                       ->
                              <-    confirm
PUT metadata, seq=N           ->
                              <-    ACK N
file chunk, seq=N+1           ->    (lost)
file chunk, seq=N+1, resent   ->
                              <-    ACK N+1
                              <-    result and file CRC
close                         ->
```

FTP doesn't retry on top of RDP. It adds the offsets, sizes, file CRC and
temporary file that RDP can't check. See the
[libcsp RDP section](https://github.com/libcsp/libcsp/blob/develop/doc/protocolstack.md#rdp).

## Packet buffers

libcsp uses preallocated buffers:

- a packet from a receive call has to be freed or passed to a send or reply
  call;
- a packet passed to a send call is freed by libcsp, also when sending fails,
  so don't free or reuse it;
- an interface passes complete packets to the router queue;
- when the pool or a queue is full, the allocation fails or the packet is
  dropped and counted.

To retry, build a new packet.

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

The counters are 8-bit, wrap at 255, and libcsp updates them without locking,
so read them as an indication. `csp counters clear` zeroes them before a run.
Parameter table 4 carries the same values, so a ground station reads them like
any other parameter.

Two table 4 parameters set tracing, locally or from the ground:
`csp_packet_trace` (0 off, 1 on) and `csp_rdp_trace` (0 off, 1 errors, 2 with the
protocol), the same settings as `csp debug` and `csp rdp`. Both take effect
immediately and neither survives a reset.

## Remote interface counters

`csp ifstat 2 KISS` reads a named interface on node 2 through CSP management.
It reports packet and byte counts, transmit and receive errors, drops,
authentication and framing errors, and the driver's interrupt count. The
remote interface name must be known beforehand.

The query has a one-second timeout. An unknown interface also times out,
because CMP has no not-found reply. Counts can wrap and change while read, and
the query itself adds traffic.

## Capturing traffic

[kfsw-csp-tools](https://github.com/dgonzalez97/kfsw-csp-tools) is an optional
host dependency pinned in `west.yml`. Its CAN/ZMQ transports, `cspdump` and
`csp-ping-server` use CSP 1. Their four-byte headers and original Wireshark
dissector do not match K-FSW's default CSP 2 configuration. The adapted
`csp-iperf` also supports CSP 2 over KISS.

The fork's `csp-kiss` entry point supports only CSP 2. It works directly on the native Linux
PTY or a serial KISS link. It implements ping, CMP interface statistics,
node discovery, log reads and passive capture.

From `k-fsw`, with Rust 1.88 or newer installed:

```bash
west update kfsw-csp-tools
./tools/kfsw-linux csp build
./tools/kfsw-linux run
```

Use the `uart_1 connected to pseudotty` path printed by that node in another
terminal. One program uses that PTY at a time:

```bash
./tools/kfsw-linux csp --device /dev/pts/7 ping --node 1 --count 5
./tools/kfsw-linux csp --device /dev/pts/7 ifstat --node 1 --interface KISS
./tools/kfsw-linux csp --device /dev/pts/7 logs --node 1 --output logs.jsonl
./tools/kfsw-linux csp --device /dev/pts/7 dump --seconds 10 --pcap-file traffic.pcap
```

The source address defaults to 16; `--baud` defaults to 115200. Both KISS and
CSP CRC32C checks are verified. An unanswered ping or interface query fails.
A capture sends nothing and records packets transmitted by the node, such as
HK beacons or pings issued from its shell. It fails if no packets arrive.

PCAP uses LINKTYPE_USER0 (147), with the original six-byte CSP 2 header and
payload, including any CSP checksum. Only KISS framing and its outer checksum
are removed. The old CSP 1/ZMQ dissector does not decode this format. Output
files must be new. Host-tool builds are separate from firmware builds, and
normal west updates leave the `host-tools` group disabled.

## Echo throughput and RTT

```bash
./tools/kfsw-linux csp perf --device /dev/pts/7 --dest-addr 1 \
  --packet-size 64 --tx-rate 640 --duration 10 --reply-timeout 1 --json
```

`perf` runs `csp-iperf` against the node's ping service; put `perf` before its
options. The source address defaults to 30 (`--src-addr`) and the baud rate
to 115200. The source must be unused and the link must have only one host
reader.

The offered rate is CSP bytes per second, including the CSP header and
checksum but not KISS framing. A reply must match both addresses, ports, a
random run ID, the sequence and the full payload. RTT uses host monotonic
time. The JSON reports unique replies, final loss, duplicate, reordered and
late replies, and RTT. Silence and trailing loss count as loss; a reordered
reply within its deadline fills its gap. The run ends after the sending
duration and the reply drain, and exits 2 on any loss.

The TX rate uses the sending window; RX rates include the final drain, whose
duration is `elapsed_seconds`. Native PTYs test the protocol; only a real link
shows its capacity. Use 64-byte packets for the smoke test; larger sizes must
fit the node's CSP buffers. `--reply-size` is for a separate CSP 1 echo
server; K-FSW's ping echoes the original size. The bench fixture is in
`tests/hil/diagnostics/README.md`.

## Discovery

```bash
./tools/kfsw-linux csp --device /dev/pts/7 discover --nodes 1,2 --output nodes.jsonl
./tools/kfsw-linux csp --device /dev/pts/7 --source 100 discover --range 1:16 --budget-ms 5000
```

`discover` queries explicit unicast addresses or an inclusive range, up to
64 addresses. It pings each node and then asks for CMP identity. It reports
`identified`, `reachable` without a valid identity, `no_reply`, `invalid_ping`,
or `not_queried` when the overall budget expires. An unanswered node is an
inventory result; an unfinished inventory exits nonzero. Its final summary
states whether every requested node was queried. `--timeout-ms` bounds each
exchange and `--budget-ms` bounds the whole inventory. Ctrl-C stops either
command; flushed records remain, without a successful completion marker.

The source address defaults to 16 and must not be among the requested nodes.
The broadcast address, 16383, is excluded. `discover` finds only nodes
reachable through the configured routes; it does not build a topology or
detect duplicate addresses. It changes no configuration or clock.

### Log history wire format

A K-FSW shell reads another node's log and journal with `log remote` and
`journal remote` (@ref logging). All integers below are big endian. Requests and replies require CSP CRC32C;
the KISS link adds its own checksum. One request is served per connection.

| Message | Fields, in order |
| --- | --- |
| Request (13 bytes) | version u8 = 2, stream u8 (0 log, 1 journal), minimum severity u8, count u16 (1 to 32), nonce u64 |
| Reply header (10 bytes) | version u8 = 2, type u8, echoed nonce u64 |
| Start, type 0 (35 bytes total) | header, format u8 (0 text, 1 dictionary), first sequence u64, exclusive end sequence u64, overwritten count u64 |
| Message, type 1 (30 to 220 bytes total) | header, sequence u64, uptime_ms u64, module u8, severity u8, flags u8, length u8, up to 190 data bytes |
| Journal event, type 3 (49 to 65 bytes total) | header, sequence u64, boot u64, UTC seconds u64, UTC valid u8, uptime_us u64, source u16, ID u16, severity u8, length u8, payload |
| End, type 2 (13 bytes total) | header, status u8, sent record count u16 |

Message flags: bit 0 truncated, bit 1 the data is a cbprintf package instead
of text, bit 2 an IEEE CRC32 of the rendered text follows the package and is
not counted in the length.

End statuses: 0 finished, 1 a requested record was overwritten, 2 no packet
buffer for a record, 3 the node does not serve that stream. Invalid requests receive no response. An exhausted packet
pool can also prevent start/end transmission, resulting in a client timeout.
The nonce distinguishes separate reads; it is not authentication. Module IDs
use `enum kfsw_log_module` from the services API. Reads do not generate a log
message themselves.

## Test topologies

The two-node software test connects two Linux processes through their
simulated UARTs:

```text
node 1                                                  node 2
router -- KISS -- native PTY -- socat -- native PTY -- KISS -- router
```

The second node uses `tests/config/linux-node2.conf`. On the NUCLEO bench,
node 2 is the board, connected through USART3 and an FTDI cable.

The multi-interface test runs a router with two links and a node on each:

```text
node 10                         router                         node 11
  KISS ---- PTY/socat ---- KISS_1 8/14   KISS_2 9/14 ---- PTY/socat ---- KISS
                                  |             |
                            10 -> KISS_1   11 -> KISS_2 via 11
```

## Route table

`csp_route_table` uses the libcsp parser's syntax. Flight can save a new
value. In Golden the parameter is read-only and reports the build setting.
`CONFIG_KFSW_CSP_ROUTE_TABLE` supplies its factory default:

```text
destination[/prefix-length] interface [via], next-entry
10 KISS_1,11 KISS_2 11
```

CSP 2 uses 14 address bits and CSP 1 uses 5. Omitting the prefix matches
a single node. `/0` matches every node. Both forms work in either version.
CSP 1 rejects prefixes longer than `/5`. Under
CSP 1 the multi-KISS test router uses
`tests/config/multi-kiss-router-csp1.overlay` for the interfaces' own `/5`
prefixes. Two entries with the same destination and prefix are both used, not
tried in order. `via` is the link-layer next hop; KISS ignores it, but `csp
routes` still shows it.

Ground node files select the factory routes with `KFSW_CSP_ROUTES`.
Use `param get csp_route_table` to inspect the requested value and
`csp routes` to inspect the active static routes. A saved change applies
at the next start. An explicitly saved empty string requests the compiled
table. The parser accepts up to 99 characters.

### Trying a flight route change

Use a staffed pass. On flight images with a boot store, a valid saved table
is trusted on the first upgrade. Later changes get one start on trial.
Keep the previous paths available for rollback.

1. Stage with `param set <node> csp_route_table "<routes>"`. No PIN is
   needed for staging. Read the value back and run
   `param verify <node> csp_route_table` until the saved value matches.
2. Restart with `csp reboot <node> <pin>`. Check
   `param get <node> csp_routes_trial` for 1 and test the required links.
3. Run `csp routes keep <node> <pin>` to confirm the active trial. Check
   that the trial flag returns to 0. A lost reply can be retried.
   Feeding the ground watchdog does not confirm a route.

The boot store records the trial before activation. A restart without
confirmation returns to the confirmed table. A failed rollback write leaves
the trial marked as spent. Losing, clearing or corrupting the parameter file,
or omitting the route entry, keeps the confirmed routes. An unreadable boot
store uses compiled routes and prevents automatic adoption. A damaged record is
replaced at that start: the compiled table becomes the confirmed one and the
old request is not tried. Stage it again for a new trial.

If a link does not open, the confirmed routes of the other links still load.
A table on trial needs all its links, otherwise the node returns to the
confirmed one.

### Golden recovery routes

Golden always starts with its own `CONFIG_KFSW_CSP_ROUTE_TABLE`. It ignores
both confirmed and trial flight routes. Changing recovery routes requires
building and ground-testing a new Golden image.

The dual-link L496 Golden profile sends nodes 3 and 17 directly over CAN,
node 16 directly over KISS and other destinations over the KISS default.
Moving node 17 to KISS in flight leaves Golden's CAN route unchanged.
Before provisioning, verify traffic in both directions on both links.
Check the effective routes too, because CSP skips entries for links that
fail to open.

### Ground watchdog and route trials

The optional `weekend` profile allows 96 hours between watchdog feeds. Append
it to both flight and Golden builds for a planned 72-hour gap plus one day of
margin. The ordinary timeout remains 24 hours. An unreachable trial can
therefore last up to four days before a watchdog reset. Golden entry depends
on the configured restart budget, never on a count of days.

### UART links

`comms uart test [interface]` does not use the route table. See the UART link
test below. A ground process joins another local process only when `k-ground
run` is given `--link-listen` or `--link-connect`; that name never enters
firmware configuration.

With several UARTs, each one is a child of a `kfsw,csp-kiss-uarts` devicetree
node. Interface names are one to nine characters from `[A-Za-z0-9_-]`, which is
the parser's limit.

## KISS

KISS frames CSP packets on a UART, escapes reserved bytes and passes decoded
packets to the router. KISS doesn't guarantee delivery or ordering; K-FSW uses CSP
CRC32 to detect corruption and RDP for file transfers.

- KFSW-Linux uses libcsp's Zephyr USART driver on a native_sim PTY.
- The NUCLEO-L496ZG uses the interrupt UART transport above: the USART3
  interrupt schedules a worker, which reads the bytes and decodes them.

The reference profiles use 115200 8N1 and the Holybro profiles 57600. See the
[KISS interface](https://github.com/dgonzalez97/kfsw-libcsp/blob/kfsw/include/csp/interfaces/csp_if_kiss.h)
in the libcsp fork the build uses.

### UART link test

`CONFIG_KFSW_CSP_UART_LINK_TEST` defaults to `n` on every target. Enable it
explicitly at both endpoints with `CONFIG_UART_INTERRUPT_DRIVEN=y` before using
the initiator or responder. Software
smokes use `tests/config/uart-link-test.conf`; production profiles opt in
separately. The extension requires polling RX or the whole-frame IRQ transport;
the legacy interrupt RX transport refuses it with `-ENOTSUP`. Ordinary CSP/KISS
remains available when the test is disabled.

`comms uart test [interface]` sends one private KISS frame, command byte
`0x0E`, and waits for one response. kfsw-comms intercepts that command before
libcsp, so the frame is not a CSP packet and does not enter the packet codec.
Command `0x00` is still forwarded to the KISS decoder. Both ends need this
responder; an older libcsp that only strips the command byte may reject the
body. There is no legacy autodetection.

The decoded body is 60 bytes: magic `KUAR`, version, type, status, flags, an
8-byte token, both nominal baud fields, a 32-byte pattern and a CRC-32C over
the command byte and the preceding body. The response pattern is the bitwise
complement of the request. The deadline is 1000 ms with no retries. The
supported range is at least 9600 baud, 8N1 and no flow control.

PASS and `BAUD_MISMATCH` are definitive. PASS means this exchange transferred
both ways at the reported configuration. It does not measure oscillator
frequency, cable margin, CSP reachability or codec operation. A missing
response is `NO_RESPONSE` with cause `undetermined`. Raw RX activity with a
bad pattern, CRC, escape or a hardware framing, parity or overrun error is
`RX_CORRUPT` and baud mismatch is only `suspected`. An unchanged request is
`SELF_ECHO`. Ordinary CSP traffic is not baud-mismatch evidence. Any UART
error, malformed control frame or test-buffer drop during the attempt blocks
a clean PASS. If both ends test simultaneously, each ignores the valid peer
request while keeping its own reservation. Neither request counts as corrupt
RX evidence; without a response both report `NO_RESPONSE` with cause
`undetermined`. Retry after the other test has ended.

The attempt reserves that UART's transmitter for at most 1000 ms. Ordinary
CSP transmission on it is refused and counted while the reservation holds.
Other UARTs stay independent. Hosted PTY output says `evidence=software` and
`baud_verification=configured-only`. Physical targets say `evidence=physical`
and `baud_verification=nominal`.

`comms uart info` keeps the CSP/KISS line `KISS tx=`. It also reports raw RX
bytes, hardware framing, parity and overrun, and link-test attempts, passes,
failures, malformed frames and drops. Hardware errors the driver cannot
report are the word `unavailable`, not zero. The test result reports raw bytes once as `rx_bytes`, followed by
`delta malformed=... drops=...`. Counter deltas use 32-bit wrapping subtraction.

## CAN

CAN uses libcsp's CAN interface on the controller chosen with `kfsw,csp-can`.
Under CSP 2 frames use CFP2, the CAN Fragmentation Protocol for 14-bit
addresses, and `CONFIG_KFSW_CSP_CAN_PREFIX_LENGTH` defaults to 14; under CSP 1
they use CFP1 and its 5-bit addresses, and the default is 5. The fields are the `CFP2_*`
and `CFP_*` definitions in
[csp_if_can.h](https://github.com/dgonzalez97/kfsw-libcsp/blob/kfsw/include/csp/interfaces/csp_if_can.h).
The NUCLEO uses CAN1 on PD0/PD1 with an external transceiver, and a Linux node
uses a SocketCAN interface. Set `CONFIG_KFSW_CSP_CAN_BITRATE` before building
the normal application, which starts the router during boot. The default is
500000 bit/s. All nodes on the bus must use the same rate.

Before routing, `board_can_speed` in table 1 accepts 125000, 250000, 500000,
800000 or 1000000 bit/s. The driver keeps the rate for the next open or
stops and restarts the open controller in place. The CSP interface, filters
and routes stay registered. Router startup waits for the change. A change
returns `-EBUSY` while libcsp retries the initial start or the router runs.
While routing, writes to `board_can_speed` are refused even for the current rate.
Calling `kfsw_can_set_bitrate()` directly with the current rate succeeds
without restarting.

If stopping fails, the rate stays unchanged. If setting the rate or starting
fails, the driver reports the error and tries to restart at the previous
rate. If that also fails, `comms can info` shows `ready: yes`, `started: no`
and `bitrate: 0`. Retry a supported rate before routing or restart the node.
Other interfaces can still carry traffic on their own routes.

Bring up a real SocketCAN adapter with:

```bash
sudo bash k-fsw/tests/hil/stm32/nucleo-l496zg/can-up.sh 500000 normal
ip -details -statistics link show can0
```

The setup script sets and verifies `txqueuelen 1000`. Check `qlen 1000` or
higher before transmitting. For another interface name, configure its bitrate
and set `sudo ip link set dev <interface> txqueuelen 1000` before use. The
default queue of 10 can fill during CFP1 firmware uploads. The native driver
currently reports success on a refused write and then waits for a completion
that never arrives, so CAN TX can stop until the ground process restarts.
A longer queue reduces this risk; driver error handling and retry are still
needed. The HIL preflight and CAN FWU scripts reject queues below 1000.

### Virtual CAN on Linux

`vcan` carries CAN frames between processes on one host. To test two Linux
nodes without hardware:

```bash
sudo k-fsw/tests/vcan-up.sh
./k-fsw/tests/can-smoke.sh
```

The first command needs root and only has to run once after a boot. The test
runs a node at address 2 against the `kfsw-gnd-can` ground role at 17, pings
both ways, reads remote parameters and checks the counters afterwards.

The interface name comes from `--can-if` at run time, so the same images run
against a real adapter by naming `can0`. A virtual bus has no bit timing: it
tests routing, framing and the services, not the wire.
The default virtual bus has no transmit queue and does not exercise a real
adapter's queue exhaustion. The physical CAN queue requirement does not apply
to this software test.

## Shell UART and CSP UART

The NUCLEO has two serial connections:

```text
ST-LINK virtual COM port <--> shell and logs
USART3 PD8/PD9           <--> FTDI 3.3 V UART <--> CSP KISS packets
```

Don't mix them up: shell text on USART3 is invalid KISS, and KISS data on the
ST-LINK console is binary noise. On Linux the shell uses stdin/stdout and CSP a
separate PTY.

## UART bench

The UART hardware test connects KFSW-Linux node 1 to NUCLEO-L496ZG node 2
through an FTDI TTL-232R-3V3 on USART3, with the ST-LINK console connected
too. It flashes the board, checks both serial connections, pings both ways,
runs `comms uart test`, checks storage, transfers 4 KiB and 16 KiB files, reads a
remote parameter and checks the KISS counters.

## Security

CSP HMAC signing and enforcement are off by default. Enable
`CONFIG_KFSW_CSP_HMAC` on peers with the same 16-byte key and verify signed
requests before enabling `CONFIG_KFSW_CSP_HMAC_REQUIRE` on the receiver.
`config/profiles/radio-crypto.conf` enables CSP signing and leaves enforcement
off. A peer built without HMAC support drops tagged packets.

With enforcement enabled, commands, remote execution, file transfer,
firmware updates and remote parameter changes require a valid tag. Before
upgrading a receiver that already requires HMAC, update any PARAM clients
that still send unsigned writes. Unsigned parameter reads and descriptor
requests remain available.
The tag covers the payload. The CSP header, including the source node, is
outside the tag. CRC32 only detects accidental corruption.

Reboots, Golden entry, firmware uploads and activations, protected parameter
writes and clock writes need the PIN of the node (`CONFIG_KFSW_NODE_PIN`), which
travels in clear text. The number of the sending node does not matter. Other
commands have no authorization. On port 0, a node drops CMP memory reads and
writes, route changes and clock writes, which cannot carry a PIN; use
`csp clock <node> sync <pin>`. Clock values must fit the signed 32-bit seconds
field and use fewer than one billion nanoseconds. A failed clock write requires
a readback to establish what the peer actually stored.

Run `tools/host-tools.sh` with Rust installed to build `csp-kiss`, `csp-iperf`
and `csp-ping-server`. The CSP 1 benchmark tests need the server next to
`csp-iperf` when pyzmq is installed. Rebuild all three after changing
`CARGO_TARGET_DIR`. Robot detects prebuilt tools automatically. Use
`KFSW_HOST_TOOLS=1 tools/ci/robot.sh` to build them before a run.
Set `KFSW_OUTPUT_ROOT=/tmp/kfsw-ci`
to keep generated CI builds and reports outside the workspace.

## Linux ZMQ interface

`config/profiles/linux-zmq.conf` selects `CONFIG_KFSW_CSP_ZMQ=y`, disables
KISS, and routes `0/0 ZMQ`. It is optional and available only for native_sim
on Linux; Pico and NUCLEO compositions do not build or link it.
The host needs `pkg-config` and the libzmq development package (`libzmq3-dev`
on Debian/Ubuntu). The maintained libcsp `csp_if_zmqhub` handles CSP framing;
its task runs in Zephyr with nonblocking host receives so native_sim keeps
scheduling. The polling interval is **PROVISIONAL: 1 ms**, rounded to ticks.

| Configuration | PROVISIONAL default | Meaning |
| --- | --- | --- |
| `KFSW_CSP_ZMQ_HOST` | `127.0.0.1` | Proxy hostname/IP; bracket IPv6 literals |
| `KFSW_CSP_ZMQ_PROXY_SUB_PORT` | `6000` | Node publishes to the proxy's subscribe endpoint |
| `KFSW_CSP_ZMQ_PROXY_PUB_PORT` | `7000` | Node subscribes to the proxy's publish endpoint |

Run libcsp's `zmqproxy` with its XSUB endpoint on port 6000 and XPUB endpoint
on port 7000. Each node needs a distinct `KFSW_CSP_ADDRESS` and the same CSP
version. These TCP links provide no authentication or encryption; protected
actions need the node PIN, as on any other link.

The registered interface is always named `ZMQ`, visible in `csp interfaces`,
`csp ifstat` and ingress provenance. The persistent `csp_route_table` can
name it; saved routes apply at boot after interface registration. Changing
endpoints requires rebuilding; changing persisted routes requires rebooting.

`tests/zmq-smoke.sh` builds two Linux nodes and libcsp's actual `zmqproxy`,
then checks ping, PARAM get/set and an 8 KiB FTP upload/download with byte
verification in both directions, refuses a reboot with a wrong PIN, and
restores a saved ZMQ route after restart. It uses isolated flash files. It is called
by `tools/ci/integration.sh`, but prints **ZMQ SMOKE: NOT RUN** if libzmq's
development files or pkg-config are absent. The current workflow installs
`socat`, not libzmq, so ZMQ is not exercised by that CI configuration.
