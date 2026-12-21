# net/core — TCP/IP stack (lwIP), sockets, DHCP/DNS/SNTP/ping, mDNS, PV NIC

Owner: net agent. Paths: `net/core/**`, `include/cz/net.h`, `third_party/lwip/**`,
`tests/host/net/**`.

## What it is
* **lwIP 2.2.1** (`third_party/lwip`, BSD-3) built as part of `net/core` (module.json
  `sources`), `NO_SYS=1`, no sockets/netconn layer. Port: `net/core/port/lwipopts.h`,
  `port/arch/cc.h`. IPv4: ARP, IP (+frag/reassembly), ICMP, RAW, UDP, TCP, DHCP, DNS,
  SNTP app, loopback netif (127.0.0.1), software checksums (generate + verify), stats.
  TCP: MSS 1460, WND 16 KB, SND_BUF 16 KB, 32 PCBs, 8 listeners, keepalive.
  Memory: 96 pool pbufs (RX, ~150 KB), lwIP heap = kernel heap (`MEM_LIBC_MALLOC`).
  Small local TCP patches, see `third_party/lwip/PATCHES.md`:
  * a FIN waits until the window has room;
  * loss recovery uses SACK and NewReno (below);
  * fast retransmits and timeouts are counted for `netstat -s`.
* **net thread** (`net_core.c`) owns RX, timers, link changes and driver TX:
  * `cz_netdev_rx()` (thread) copies the frame into a pbuf and queues it;
    `cz_netdev_rx_irq()` copies into a 16-slot ring (IRQ-safe).
  * netif `linkoutput` copies the frame into a TX queue; the net thread calls
    `dev->tx()` *outside* lwIP, so drivers may block (SDIO). Because the scheduler is
    cooperative and nothing blocks inside lwIP, any thread may call the raw API
    directly (socket layer); `LWIP_ASSERT_CORE_LOCKED` panics if called from an IRQ.
  * Sleeps until the next lwIP timeout or a kick (no polling). No link and no TCP
    state: sleeps forever (0 wakeups). Link up but idle (DHCP bound, no TCP, no
    DNS/SNTP in flight, 3 s without traffic): housekeeping timers run every 10 s
    (measured 0.1 wakeups/s instead of 2/s). `netstat` shows the wakeup counter.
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
  link and address. A **wired** one (`cz_netdev_t.wired`, set by the USB Ethernet driver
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
  Flow control: received data is acknowledged to the window only when read.
  `cz_sock_close` may be called while another thread is blocked on the socket.
* UDP `cz_udp_open/sendto/recvfrom/close` (32-datagram queue per socket, broadcast ok,
  recvfrom returns -CZ_ETIMEDOUT on timeout).
* `cz_ping` (raw ICMP echo), `cz_sntp_sync` (lwIP SNTP app; sets `cz_wallclock_set_us` with the
  microseconds of the answer plus the time since it arrived, and `cz_rtc_set` rounded to the second).

## mDNS and DNS-SD (`net_mdns.c`)
* lwIP's responder (`apps/mdns`, `LWIP_MDNS_RESPONDER`) on every interface: it answers for
  `HOSTNAME.local` (`net.hostname`, default `cardputer`; after a conflict `NAME-2`, ...) and announces
  `_ssh._tcp` and, with `ssh.sftp`, `_sftp-ssh._tcp` on `ssh.port` while `ssh.enabled`. So
  `ssh cardputer@cardputer.local` works, and SSH/SFTP clients that browse DNS-SD list the device.
  `net.mdns=0` turns it off.
* Lookups of `NAME.local` (`ping printer.local`, `ssh`, `wget`) go to 224.0.0.251:5353 and the answer
  comes back by unicast (`LWIP_DNS_SUPPORT_MDNS_QUERIES`, RFC 6762 6.7 legacy unicast).
* Needs IGMP (`LWIP_IGMP 1`) to join 224.0.0.251; the WiFi chip passes only that multicast group
  (`drivers/wifi/cyw43`, `mcast_list`), so other multicast traffic still does not wake the CPU.
  Probing and announcements run for a few seconds after an address change; afterwards the responder
  only works when a query arrives (no periodic timer while idle).
* `mdns` shows the name, the services and conflicts; `mdns announce` announces again.
* QEMU's slirp NAT does not carry multicast, so this is checked on the device only (run 38 in
  docs/HW_BRINGUP.md: macOS resolves `cardputer.local` and lists `_ssh._tcp` and `_sftp-ssh._tcp`).

## Shell commands (net_cmds.c)
`ifconfig`, `ping [-c n] host`, `nslookup name`, `ntp [server]`, `mdns [announce]`, `netstat [-s]`
(sockets, PCBs, pools, protocol counters, TCP fast retransmits and timeouts, net thread wakeups),
`http [-p] url` (HTTP/1.0 GET: status line, body size, throughput; `-p` prints the
body), `tcpecho [port [echo|discard|source]]` / `tcpecho stop` (test server: echo, receive only, or send
a pattern until the peer closes; throughput from a PC).

## Tests
* Host unit tests: `sh tests/host/net/run.sh` — IP/URL/HTTP helpers and the PV ring
  framing incl. u32 wrap-around (116k checks, ASan/UBSan).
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
  Both print `NETTEST PASSED`.
* Manually verified with the shell over czrun `serial`: all commands above, WiFi
  connect/disconnect (`wifi connect CardputerNet cardputer`) → link/DHCP, the 30 s
  grace release and re-lease, 5 MB HTTP download (~1.3 MB/s, limited by the 10 ms PV
  poll), sshd banner through the forward.

## Limitations / TODO
* IPv4 only (lwIP IPv6 is vendored but disabled). No TLS (`http` is plain HTTP).
* PV RX latency is bounded by the 10 ms PV poll (no doorbell in the ABI): ~1.3 MB/s
  downloads, ~7-10 ms ping to the gateway.
* UDP socket queue (32) and IRQ RX ring (16 frames) drop on overflow (counted).
* Real WiFi (CYW43, drivers/wifi) path is untested here: it must register a
  `cz_netdev_t` and call `cz_netdev_rx`/`cz_netdev_link`; `dev->tx` may block.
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
* No multicast/IGMP/mDNS yet (lwIP mdns app vendored, not built).
