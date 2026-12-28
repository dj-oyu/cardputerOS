# Local changes to lwIP 2.2.1 (STABLE-2_2_1_RELEASE)

Only `src/` and `COPYING`/`README` of the upstream release are vendored.
Configuration lives in `net/core/port/` (lwipopts.h, arch/cc.h).

1. FIN beyond the receive window (marked `CardputerOS patch`):
   `src/include/lwip/priv/tcp_priv.h` (macro `CZ_TCP_FIN_BLOCKED`),
   `src/core/tcp_out.c` (`tcp_output`), `src/core/tcp.c` (`tcp_slowtmr` persist).
   Upstream checks only a segment's data against the send window, so a FIN that
   follows data exactly filling the peer's window is sent out of window; an RFC
   conforming receiver drops it and the close then waits for a retransmission
   timeout (~1.5 s after every bulk transfer over loopback). The FIN is now held
   back until the window has room (window update or persist probe), except when
   the segment alone fills the peer's largest window (tiny-window peers).
   Covered by `net/core/net_selftest.c` ("close N ms" / "late reader").

2. Duplicate ACKs from SACK (marked `CardputerOS patch`):
   `src/core/tcp_in.c` (`tcp_parseopt`, `tcp_receive`),
   `src/include/lwip/tcp.h` (`cz_sack_high`),
   `src/include/lwip/priv/tcp_priv.h` (`LWIP_TCP_OPT_SACK`).
   * **Upstream.** lwIP counts a duplicate ACK only when it is empty and the window is unchanged.
     It does not read SACK blocks.
   * **The failure.** With a peer that sends data of its own (an echo, SSH), every duplicate ACK
     rides on the peer's data. A lost segment then waited for the retransmission timeout:
     1.0-1.5 s, many times a minute on WiFi.
   * **The patch.** With `LWIP_TCP_SACK_OUT` on, SACK is negotiated. A SACK block above the
     acknowledgment number that covers data the peer had not SACKed before makes the segment a
     duplicate ACK, whatever its length or window (RFC 6675 "DupAck").
   * **Why only new blocks.** Counting repeated blocks too (the peer repeats them in every segment)
     inflated the congestion window during recovery and caused more losses.

3. NewReno (RFC 6582) (marked `CardputerOS patch`):
   `src/core/tcp_in.c` (`tcp_receive`), `src/core/tcp_out.c` (`tcp_rexmit_fast`),
   `src/include/lwip/tcp.h` (`cz_recover`).
   * **Upstream.** lwIP leaves fast recovery on the first ACK of new data. A second loss in the same
     window then needed three new duplicate ACKs, or the timeout.
   * **The patch.** An ACK below the `snd_nxt` of the fast retransmit (a partial ACK) resends the
     next unacknowledged segment at once. It also deflates the window by the acknowledged amount
     plus one segment, and stays in recovery.

4. Counters (marked `CardputerOS patch`): `src/core/tcp.c` defines `cz_tcp_fast_rexmits` (fast
   retransmits, NewReno ones included) and `cz_tcp_rto_rexmits` (timeouts), declared in
   `tcp_priv.h`. They are printed by `netstat -s`.

Patches 2 and 3 are covered by `net/core/net_selftest.c` ("sack", a scripted TCP peer on the
fake Ethernet netdev that loses two segments). Each part removed on its own fails it.

5. IPv6 timers on demand (marked `CardputerOS patch`): `src/core/timeouts.c`. With
   `CZ_LWIP_ONDEMAND_TIMERS`, the IGMP, ND6, MLD, IPv6 reassembly and DHCPv6 timers are not in the
   cyclic table. Upstream runs them for ever (the MLD and IGMP ones 10 times a second), which would
   wake an idle CPU; `net/core/net_ip6.c` runs them while they have something to do.

6. Neighbour discovery (marked `CardputerOS patch`): `src/core/ipv6/nd6.c`, `src/core/ipv6/dhcp6.c`.
   * **Hooks.** `LWIP_HOOK_ND6_AUTOCONFIG_IID` chooses the interface identifier of an address per
     prefix (RFC 7217; upstream copies the one of the link-local address). `LWIP_HOOK_ND6_RDNSS` and
     `LWIP_HOOK_DHCP6_DNS` hand the DNS servers to the port; upstream writes them over the IPv4 ones.
   * **Path MTU.** A Packet Too Big message only lowers the path MTU, and not below 1280 (RFC 8201).
     Upstream stores any value: a forged tiny one gave `ip6_frag()` a fragment size of zero or less.
   * **Silent routers.** Upstream solicits a router that does not answer every second until its
     lifetime ends. After the normal number of probes it is now stale (or left alone when its
     address was never resolved) until there is something to send.
   * **Router solicitation.** `nd6_restart_netif()` sends the first one at the next tick instead of
     up to 4 s later.

7. mDNS over one family (marked `CardputerOS patch`): `src/apps/mdns/mdns.c`
   (`mdns_probe_and_announce`). With IPv4 and IPv6 built in, upstream finishes probing only when
   probes go out over both, so an interface with one kind of address never answered, and it tried
   again every 250 ms for ever. It now probes over the families that have an address, and stops the
   timer without any (the address change starts it again).

Patches 5 to 7 are covered by `net/core/net_selftest6.c` (a scripted router and neighbours) and
`tests/integration/test_ipv6.py`.

8. Empty ACK at a zero receive window in `src/core/tcp_in.c` (`tcp_receive`).
   When both loopback peers fill their receive windows, acknowledge-only
   segments at RCV.NXT must be accepted. The previous inclusive range ended
   at RCV.NXT - 1, so both peers repeatedly acknowledged each other's ACK
   and loopback processing starved the readers. The exception applies only
   to empty segments at RCV.NXT. See the simultaneous paused readers in
   `tests/integration/node_net.py`.
