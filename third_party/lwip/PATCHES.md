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
