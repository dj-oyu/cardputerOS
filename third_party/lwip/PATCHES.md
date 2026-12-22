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

2. Empty ACK at a zero receive window in `src/core/tcp_in.c` (`tcp_receive`).
   When both loopback peers fill their receive windows, acknowledge-only
   segments at RCV.NXT must be accepted. The previous inclusive range ended
   at RCV.NXT - 1, so both peers repeatedly acknowledged each other's ACK
   and loopback processing starved the readers. The exception applies only
   to empty segments at RCV.NXT. See the simultaneous paused readers in
   `tests/integration/node_net.py`.
