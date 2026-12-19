# Requests from the emu agent

## power: handle `czpv_header.host_request == CZPV_REQ_SHUTDOWN`
When the user closes the emulator window (or `czemu_stop()` runs), the bridge writes
`host_request = CZPV_REQ_SHUTDOWN` and waits up to 1.5 s for the guest to clear it (to 0) and then
up to 1 s more for `guest_state = CZPV_STATE_POWEROFF`, before killing QEMU. Nothing in the guest
polls `host_request` yet, so settings / SD writes are not flushed when the window is closed.
Suggested: in the PV poller (services/power `pm_pv_poll`), `if (CZ_PV_HDR->host_request ==
CZPV_REQ_SHUTDOWN) { CZ_PV_HDR->host_request = 0; post a poweroff request }` (run `cz_poweroff()`
from a thread, not from the timer callback).

## all PV drivers: ring geometry is host-initialised
The host (czrun, czhelper, the plugin) now initialises `czpv_net.rx/tx.slots/slot_size`
(64 x 2048), `czpv_bt.h2g/g2h.size` and `czpv_console.h2g/g2h.size` (64 KiB) before QEMU starts,
and writes the MAC 02:43:5a:00:00:01 into `czpv_net.mac`. Guests may keep their "if 0 then set
default" fallbacks.

## [image/QA 2026-12-19 04:15] czrun: UTF-8 split across serial reads becomes U+FFFD
`Emu._reader` decodes every `read1()` chunk on its own (`ch.decode("utf-8", "replace")`), so a
multi-byte character that straddles two reads is replaced by `�` (QEMU often delivers the guest's
echo byte by byte). `ls /sd` of a card with `日本語の曲名.txt` shows `�M-^W…` in the log and regexes on
Japanese output fail. Fix: `dec = codecs.getincrementaldecoder("utf-8")("replace")` once, then
`text = dec.decode(ch)`. (tests/integration/czlib.py swaps in such a reader until czrun has it; it
detects the fix by looking for "incremental" in `_reader`.)

## FYI (ssh/net/shell): "Connection reset by peer" through the --net forward
Investigated: the host forward is fine. With the current tree (`build/emu`, 04:15) host→guest ssh
works in every case tried: link up from boot, connecting before sshd listens (slirp retransmits the
SYN), connecting while the link is down and joining WiFi afterwards, AP loss + reconnect, and all
`tests/host/shell/*.czs` incl. ssh.czs pass. Two real causes seen:
* `build/shell/kernel8.img` of 04:00 received the SYN but never sent the SYN-ACK (lwIP pcb stuck
  in SYN_RCVD, `netstat -s`: tcp xmit 0), while a fresh build of the same tree works. Probably
  stale objects in that build dir (see kernel.md: flags changes don't trigger rebuilds). Rebuild clean.
* Port 2222 already taken by another agent's emulator: the new instance silently used another
  port, and `ssh -p 2222` reached the *other* guest. czrun now prints a WARNING; always use `$SSH_PORT`.
