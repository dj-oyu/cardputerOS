# net/core — TCP/IP stack (lwIP), sockets, DHCP/DNS/SNTP/ping, mDNS, PV NIC

Owner: net agent. Paths: `net/core/**`, `include/cz/net.h`, `third_party/lwip/**`,
`tests/host/net/**`, `tests/integration/test_ipv6.py`.

## What it is
* **lwIP 2.2.1** (`third_party/lwip`, BSD-3) built as part of `net/core` (module.json
  `sources`), `NO_SYS=1`, no sockets/netconn layer. Port: `net/core/port/lwipopts.h`,
  `port/arch/cc.h`. IPv4: ARP, IP (+frag/reassembly), ICMP, RAW, UDP, TCP, DHCP, DNS,
  SNTP app, loopback netif (127.0.0.1), software checksums (generate + verify), stats.
  TCP: MSS 1460 (sending over IPv4 beyond the local network: 1360, because many lines
  carry less than 1500 bytes and lwIP does not find out), WND 16 KB, SND_BUF 16 KB, 32 PCBs, 8 listeners, keepalive.
  Memory: 96 pool pbufs (RX, ~150 KB), lwIP heap = kernel heap (`MEM_LIBC_MALLOC`).
  IPv6: see its section below. Local patches, see `third_party/lwip/PATCHES.md`:
  * a FIN waits until the window has room;
  * loss recovery uses SACK and NewReno (below);
  * fast retransmits and timeouts are counted for `netstat -s`;
  * IPv6: timers on demand, hooks, path MTU limits, mDNS with one address family.
* **net thread** (`net_core.c`) owns RX, timers, link changes and driver TX:
  * `cz_netdev_rx()` (thread) copies the frame into a pbuf and queues it;
    `cz_netdev_rx_irq()` copies into a 16-slot ring (IRQ-safe).
  * netif `linkoutput` copies the frame into a TX queue; the net thread calls
    `dev->tx()` *outside* lwIP, so drivers may block (SDIO). Because the scheduler is
    cooperative and nothing blocks inside lwIP, any thread may call the raw API
    directly (socket layer); `LWIP_ASSERT_CORE_LOCKED` panics if called from an IRQ.
  * Sleeps until the next lwIP timeout or a kick (no polling). No link and no TCP
    state: sleeps forever (0 wakeups). Link up but idle (DHCP bound, no TCP, no
    DNS/SNTP in flight, no pending IGMP reports, 3 s without traffic):
    housekeeping timers run every 10 s. `netstat` shows the wakeup counter.
* **Link handling**: `cz_netdev_link(up)` → `netif_set_link_up` + DHCP start (hostname
  from setting `net.hostname`, default `cardputer`). Link down → keep the lease for 30 s
  (WiFi blips do not kill SSH sessions; lwIP re-requests the address on link up), then
  `dhcp_release_and_stop`. Static config: `cz_net_set_static()` or settings
  `net.ip`, `net.netmask`, `net.gateway`, `net.dns` (applied to the first netdev).
* **Auto SNTP**: on the first lease a background SNTP sync (`net.ntp_server`, default
  `pool.ntp.org`, disable with `net.ntp_auto=0`) sets wall clock + RTC, then stops
  (gives up after 30 s, retried on the next lease).
* **Default route**: lwIP's default netif is the first registered netdev until one gets an
  address. After that, on every address or link change, `pick_default()` chooses an interface with
  link and address, one with IPv4 before one with IPv6 only. A **wired** one (`cz_netdev_t.wired`, set by the USB Ethernet driver
  `eth0`..) wins over WiFi; the change is logged ("default route via eth0"). `cz_net_info()`
  reports the default interface, and `cz_netinfo_t.wired` says whether it is wired (home screen and
  status bar).
* **USB Ethernet**: CDC ECM adapters on the USB host side, including the board's SR9900A wired LAN,
  register as `eth0`..`eth3` ([usb-host.md](usb-host.md)).
* **PV NIC** (`pv_net.c`, `pv_netring.h`): registered as `pv0` on `CZ_PLATFORM_EMU` when
  the host announces `CZPV_F_NET`. Frames over the `czpv_net` rx/tx rings exactly per
  `include/cz/pv.h` (slot = u32 LE length + frame; geometry defaults to the ABI
  constants if the host left it 0). MAC from `czpv_net.mac`. The 10 ms PV poller
  drains RX (up to 64 frames) and follows `link_up`. TX waits up to 20 ms when the ring
  is full instead of dropping.

## API (include/cz/net.h)
Existing contract + additive functions; semantics are documented in the header.
* netdevs: `cz_netdev_register/rx/link`, `cz_netdev_rx_irq` (new).
* info: `cz_net_info`, `cz_net_wait_ip`, `cz_net_stats`, `cz_ip_to_str`, `cz_ip_from_str`,
  `cz_net_set_static`.
* DNS `cz_dns_resolve` (dotted quads and `localhost` resolve locally; -CZ_ENOENT for
  NXDOMAIN, -CZ_EHOSTUNREACH without DNS server).
* TCP `cz_tcp_connect/listen/accept`, `cz_sock_read/write/close/peer` plus
  `cz_sock_abort` (RST), `cz_sock_shutdown` (half close), `cz_sock_avail`,
  `cz_sock_set_nodelay` (default nodelay), `cz_sock_set_keepalive`,
  `cz_sock_set_notify` (semaphore for multi-source waits), `cz_sock_local`.
  `cz_sock_set_notify_bits` also ORs a caller-selected mask into a shared
  32-bit word before posting. The owner must keep the word alive until
  detaching and read/clear it without yielding on the cooperative core.
  For event-driven clients, start IPv4 resolution with `cz_dns_start`.
  On -CZ_EAGAIN keep the ticket until `cz_dns_finish` returns a result
  or cancel with a NULL output. Then use `cz_tcp_start`, attach the
  semaphore and check `cz_tcp_status`. Use `cz_tcp_bind_listen` for a
  specific local IPv4 address or ephemeral port. Accept and read with a
  zero timeout. Advance writes by the positive byte count returned by
  `cz_sock_try_write`. Recheck readiness after wakeup. Detach notifications
  and cancel outstanding tickets before destroying the semaphore.
  Flow control: received data is acknowledged to the window only when read.
  `cz_sock_close` may be called while another thread is blocked on the socket.
* UDP `cz_udp_open/sendto/recvfrom/close` (32-datagram queue per socket, broadcast ok,
  recvfrom returns -CZ_ETIMEDOUT on timeout).
* `cz_ping` (raw ICMP echo), `cz_sntp_sync` (lwIP SNTP app; sets `cz_wallclock_set_us` with the
  microseconds of the answer plus the time since it arrived, and `cz_rtc_set` rounded to the second).

## IPv6 (`net_ip6.c`, `net_addr.c`)
On by default (`net.ipv6=1`), next to IPv4. Changes to the settings apply at the next link up.

* **Addresses.** SLAAC: a link-local address at link up, then one per prefix the router advertises,
  each after a duplicate check (1 s; an address in use is replaced by another one, up to 3 times).
  About 3 s after the link is up, the device has its routable address. `net.ipv6_id` chooses the
  interface identifier:
  * `stable` (default): RFC 7217, a hash of the prefix, the MAC and a random secret in
    `/sd/system/ipv6.key`. It stays the same in one network, differs between networks, and does not
    show the MAC. Without a writable card it changes at every boot;
  * `random`: a new one at every link up;
  * `mac`: EUI-64, made from the MAC.
* **DNS servers** come from the router (RDNSS) or from stateless DHCPv6 when the router asks for it.
  They are used when IPv4 gave none: with both in the table, a name that does not exist would be asked
  at every server, and a dead IPv6 server would hold that up. `ifconfig` shows them as `dns6`.
* **Names.** `cz_tcp_connect` asks for A and AAAA at the same time, AAAA only when the network has a
  route for it (for `.local` names, a link-local address is enough). When A arrives first, it waits
  50 ms more for AAAA. "No AAAA" is remembered for a minute.
* **Order and fallback.** `net_addr_order`: a global address goes first when we have a global one, but
  after IPv4 when we only have a unique local one (fc00::/7). The second address is tried after
  250 ms, or at once when the first fails (after RFC 8305). When IPv4 had to step in twice, it goes
  first for 10 minutes or until the link changes. So broken IPv6 costs 250 ms, twice.
* **Listeners** accept both families (`netstat`: `*:22`).
* **Who can connect.** With IPv6 there is no NAT between the device and the internet, and sshd is on
  by default with a well-known password. So TCP connections over IPv6 are accepted only from
  the local network: link-local and unique local addresses, and the /64 prefixes of our own addresses.
  Others are dropped without an answer and counted (`netstat -s`). `net.ipv6_inbound=1` accepts all: set
  your own SSH password, or use keys, first. What listens:

  | Port | What | From where over IPv6 |
  |---|---|---|
  | TCP 22 (`ssh.port`) | sshd, `ssh.enabled` | local network (`net.ipv6_inbound`) |
  | TCP, any | `tcpecho` while it runs, listeners of ELF apps | local network (`net.ipv6_inbound`) |
  | UDP 5353 | mDNS responder | local network, always |
  | UDP, short-lived | DNS, SNTP and DHCPv6 clients; sockets of apps (`cz_udp_open`) | anywhere (lwIP matches the replies to the first two) |

  The device answers ICMPv6 echo from anywhere.
* **Power.** lwIP's IPv6 timers are not cyclic here (patch 5). `net_ip6_timers()` runs them while an
  address is being checked, a neighbour resolved or a group reported; otherwise the seconds are
  counted at the next wakeup. Idle, the net thread woke 4 to 5 times in 43 s with IPv6 and 4 times before
  (emulator, link up).
* **Multicast filter.** `cz_netdev_t.set_mcast` gets the complete list of groups in use: mDNS
  (IPv4 and IPv6), all nodes (router advertisements) and the solicited-node groups of our addresses.
  CYW43 gives it to the firmware (`mcast_list`), so other multicast traffic does not wake the CPU. USB
  Ethernet and the PV NIC pass everything.
* **After a reconnect** (within the 30 s grace of IPv4), addresses and routers stay but expire after
  20 s unless the router advertises them again; so the way back into the same network does not
  break connections, and another network does not inherit them. After the grace everything goes.
* **API.** `cz_ipaddr_t` and the `_ip` calls in `include/cz/net.h`; the u32 calls stay IPv4 only (the
  header says what they return for an IPv6 peer). Text: RFC 5952, `fe80::1%wlan0`, `[v6]:port`.
* **Tests.** `sh tests/host/net/run.sh` (parsing against the host's `inet_pton`, order, fallback,
  identifiers), `net_selftest6.c` (a scripted router: duplicate address, MTU, inbound policy,
  mDNS policy, fragments, forged Packet Too Big, 20,000 damaged packets, change of network) and
  `run_all.py -k ipv6` (libslirp: SLAAC, AAAA, TCP, SSH, dead IPv6, IPv6 only, off).
* **Emulator.** libslirp routes `fd43:5a::/64` (host `::2`, DNS `::3`). The environment of czrun changes
  that: `CZEMU_NET6=off|PREFIX::`, `CZEMU_NET4=off`, `CZEMU_DNS=NAME=ADDR,...`,
  `CZEMU_BLACKHOLE=ADDR,...` (`emu/core/net_slirp.c`); `--hostfwd 'tcp:8022-[fd43:5a::...]:22'` forwards
  from the host's `[::1]`.
* **Missing.** Stateful DHCPv6 and static IPv6 addresses; temporary addresses (RFC 8981); NAT64
  discovery (on IPv6-only networks, only names with AAAA records work). One address per family is
  tried for a name. A lower path MTU leads to fragments, not smaller TCP segments. In a network
  without DHCPv4, the DHCP client keeps asking (3 wakeups/s, as before).
* **Not run on the device yet**: the `mcast_list` with IPv6 groups, and IPv6 over WiFi and wired LAN.

## mDNS and DNS-SD (`net_mdns.c`)
* lwIP's responder (`apps/mdns`, `LWIP_MDNS_RESPONDER`) on every interface: it answers for
  `HOSTNAME.local` (`net.hostname`, default `cardputer`; after a conflict `NAME-2`, ...) and announces
  `_ssh._tcp` and, with `ssh.sftp`, `_sftp-ssh._tcp` on `ssh.port` while `ssh.enabled`. So
  `ssh cardputer@cardputer.local` works, and SSH/SFTP clients that browse DNS-SD list the device.
  `net.mdns=0` turns it off.
* It answers over IPv4 and IPv6 with the A and AAAA records of the interface. IPv6 queries from
  outside the local network are dropped.
* Lookups of `NAME.local` (`ping printer.local`, `ssh`, `wget`) go to 224.0.0.251:5353 and the answer
  comes back by unicast (`LWIP_DNS_SUPPORT_MDNS_QUERIES`, RFC 6762 6.7 legacy unicast).
* Joins 224.0.0.251 (IGMP) and ff02::fb (MLD); the WiFi chip passes only the groups in use
  (`drivers/wifi/cyw43`, `mcast_list`), so other multicast traffic still does not wake the CPU.
  Probing and announcements run for a few seconds after an address change; afterwards the responder
  only works when a query arrives (no periodic timer while idle).
* `mdns` shows the name, the services and conflicts; `mdns announce` announces again.
* QEMU's slirp NAT does not carry multicast, so this is checked on the device only (run 38 in
  docs/HW_BRINGUP.md: macOS resolves `cardputer.local` and lists `_ssh._tcp` and `_sftp-ssh._tcp`).

## Shell commands (net_cmds.c)
`ifconfig`, `ping [-4|-6] [-c n] host`, `nslookup [-4|-6] name`, `ntp [server]`, `mdns [announce]`, `netstat [-s]`
(sockets, PCBs, pools, protocol counters, TCP fast retransmits and timeouts, net thread wakeups),
`http [-p] url` (HTTP/1.0 GET: status line, body size, throughput; `-p` prints the
body), `tcpecho [port [echo|discard|source]]` / `tcpecho stop` (test server: echo, receive only, or send
a pattern until the peer closes; throughput from a PC).

## Tests
* Host unit tests: `sh tests/host/net/run.sh` — IP/URL/HTTP helpers, addresses of
  both families, and the PV ring framing incl. u32 wrap-around (671k checks, ASan/UBSan).
* Self test: `python3 tools/build.py -B build/net/st -j4 -D CZ_SELFTEST_NET`, then
  `sh tests/host/net/emu_net_test.sh` (builds + runs both parts):
  1. plain QEMU (`czrun --no-pv`): loopback echo, read/accept timeouts, refused, no
     route, FIN/RST/half-close semantics, close from another thread, listener close
     wakes accept, 8 concurrent clients x 256 KiB, 4 MiB transfer (~100 MiB/s in QEMU,
     checksum + close latency), late reader + FIN, 100 sequential connections, UDP
     (truncation, timeout, EBUSY, bursts), ping, DNS local, leak check (sockets, PCBs,
     pbufs, lwIP heap); fake Ethernet netdev `veth0` with a scripted peer (ARP, ICMP,
     UDP echo through thread and IRQ RX paths, static IP, link down).

     The peer also plays a TCP peer on port 9 for loss recovery (`test_veth_sack`):
     * it loses two segments of a 35 KB send;
     * it answers with data that carries the duplicate ACKs and SACK blocks, and repeats
       the first block twice;
     * the test checks the first hole is resent after three *new* blocks;
     * it checks the second hole is resent at the partial ACK;
     * it checks there is no retransmission timeout.

     Each of the three parts of the lwIP patch, removed on its own, fails this test.
  2. `czrun --net --net-link-up` (libslirp): DHCP lease 10.0.2.15, ping 10.0.2.2,
     DNS (`example.com`, NXDOMAIN), HTTP GET from a host `python3 -m http.server`
     (10.0.2.2:18080), echo server on guest :22 driven by
     `tests/host/net/echo_client.py` through the 2222 forward (300 KB), SNTP.
     Then the IPv6 part (`net_selftest6.c`, 40 s), which part 1 runs too.
  Both print `NETTEST PASSED`.
* Manually verified with the shell over czrun `serial`: all commands above, WiFi
  connect/disconnect (`wifi connect CardputerNet cardputer`) → link/DHCP, the 30 s
  grace release and re-lease, 5 MB HTTP download (~1.3 MB/s, limited by the 10 ms PV
  poll), sshd banner through the forward.

## Limitations / TODO
* IPv6: see "Missing" in its section.
* `http` is a plain HTTP test client. HTTPS, `wget` and `curl` are in `net/tls` ([tls.md](tls.md)).
* The optional [JS runtime](apps.md#preparing-tls-files) has TLS and HTTPS of its own over the same event-driven socket API.
* PV RX latency is bounded by the 10 ms PV poll (no doorbell in the ABI): ~1.3 MB/s
  downloads, ~7-10 ms ping to the gateway.
* UDP socket queue (32) and IRQ RX ring (16 frames) drop on overflow (counted).
* The tests here use the PV NIC and the virtual interfaces. WiFi (CYW43) and the wired LAN have run on
  the device over IPv4 ([wifi.md](wifi.md), [usb-host.md](usb-host.md), docs/HW_BRINGUP.md).
* A driver whose TX queue is full should wait in `dev->tx` (briefly, with a timeout) rather than
  fail: `tx_drain` drops a frame `dev->tx` refuses, and every dropped TCP segment costs a
  retransmission. On the device, dropping made the USB Ethernet send 14 times slower
  (0.55 vs 8 MiB/s each way); CYW43 and CDC ECM wait up to 50 ms.
* **Loss recovery.**
  * **The problem.** Upstream lwIP counts only empty ACKs with an unchanged window as duplicate
    ACKs (RFC 5681). A peer that sends data of its own, such as an echo or an SSH session,
    piggybacks every duplicate ACK on its data. Each lost segment then waited for the
    retransmission timeout, 1.0-1.5 s because the RTO is measured in 500 ms ticks.
  * **The fix (our patch).**
    * SACK is negotiated (`LWIP_TCP_SACK_OUT`).
    * An ACK that SACKs data above its acknowledgment number, data not SACKed before, counts as
      a duplicate ACK even when it carries data or a new window (RFC 6675).
    * A partial ACK in fast recovery resends the next hole at once (NewReno, RFC 6582).
  * **On the device**, 90 s WiFi echoes on a noisy day (wifi.md):
    * before: 0.63-1.23 MiB/s each way, 10 or more one-second stalls per run;
    * now: 1.65-1.72 MiB/s, one stall in 270 s.
  * **Still missing.**
    * A SACK scoreboard: one hole is resent per round trip.
    * Limited transmit (RFC 3042): a loss with fewer than four segments in flight still waits
      for the timeout.
    * The 500 ms RTO granularity.
  * **CYW43439 firmware.** Its TCP ACK ratio used to drop such segments (0.13 MiB/s each way in an
    echo). The driver turns it off (1.7 MiB/s, see [wifi.md](wifi.md)).
* IPv4 multicast for apps: per-socket membership (`cz_udp_membership()`) over lwIP's IGMP, with 16 group entries
  including the all-systems group of each interface and the stack's own (mDNS). Closing a socket
  releases its memberships; shared binds need reuse on every socket. IPv6 groups are joined by the stack only.
