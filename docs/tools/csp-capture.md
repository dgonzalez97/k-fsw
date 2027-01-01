# Capture CSP traffic<!-- {#csp_capture} -->

Record KISS traffic from a Linux node, then inspect the CSP addresses, ports
and payload in Wireshark. See @ref communications
for interface counters and routing.

## Record a capture

From `k-fsw`, with Rust 1.88 or newer installed:

```bash
west update kfsw-csp-tools
./tools/kfsw-linux csp build
./tools/kfsw-linux run
```

Use the `uart_1 connected to pseudotty` path printed by that node in another
terminal. One program uses that PTY at a time.

```bash
./tools/kfsw-linux csp --device /dev/pts/7 ping --node 1 --count 5
./tools/kfsw-linux csp --device /dev/pts/7 ifstat --node 1 --interface KISS
./tools/kfsw-linux csp --device /dev/pts/7 logs --node 1 --output logs.jsonl
./tools/kfsw-linux csp --device /dev/pts/7 dump --seconds 10 --pcap-file traffic.pcap
```

- The source address defaults to 16 and `--baud` to 115200.
- KISS and CSP CRC32C checks are both verified.
- An unanswered ping or interface query fails.
- A capture sends nothing and fails if no packets arrive. Generate traffic with HK beacons
  or pings from the node's shell.
- PCAP uses LINKTYPE_USER0 (147) with the six-byte CSP 2 header, payload and any CSP
  checksum.
- Output files must be new.

[kfsw-csp-tools](https://github.com/dgonzalez97/kfsw-csp-tools) is optional and pinned in
`west.yml`. A plain `west update` skips it.

| Tool | CSP version |
| --- | --- |
| `csp-kiss` | CSP 2 only, on the native Linux PTY or a serial KISS link |
| CAN/ZMQ transports, `cspdump`, `csp-ping-server` | CSP 1 |
| `csp-iperf` | CSP 1, and CSP 2 over KISS |

The CSP 1/ZMQ Wireshark dissector expects four-byte headers and does not decode CSP 2
captures.

## Inspect the packets

The workspace pin supports saved captures. For the CSP 2 plugin and live
streaming, use the [CSP tools with Wireshark support](https://github.com/dgonzalez97/kfsw-csp-tools/tree/9cabc2f6eccc07dd5f81299daa04da2b3efbe79a)
in a separate checkout. From that checkout, open the saved capture with

```bash
wireshark -X lua_script:wireshark-dissector/csp2.lua -r /path/to/traffic.pcap
```

![Wireshark decodes a CSP 2 identification reply from a Linux node.](../media/wireshark-csp2.png)

For live traffic, build the newer client and substitute your serial device.

```bash
cargo build --release --bin csp-kiss
target/release/csp-kiss --device /dev/pts/7 dump --seconds 3600 --pcap-file - | \
  wireshark -X lua_script:wireshark-dissector/csp2.lua -k -i -
```

Use the matching CSP version and link format when opening CAN or ZMQ
captures. The raw CSP 2 plugin expects USER0 frames.
