# Bluetooth controller simulator (emu/sim/bt)

Host-side HCI controller for the CardputerOS emulator: the guest's BT stack
(drivers/bt, PV transport `pv-h4`) talks raw H4 over the `czpv_bt` byte rings
(include/cz/pv.h); this library is the controller on the other end.

* Files: `bt_sim.h` (API), `bt_sim.c` (controller + remote devices + L2CAP/AVDTP
  sink), `sbc_dec.c` (SBC decoder for the simulated headphones), `sim_hfp.c` (their
  hands-free unit: RFCOMM, AT commands), `sim_ble.c` (the LE keyboard: SMP, GATT),
  `aac_dec.c` (glue to the AAC decoder of `lib/codecs`; without it, and
  `bt_sim_set_aac()`, the headphones offer SBC only).
  Compile all `*.c` in this directory but, if you like, `aac_dec.c`; plain C99, no dependencies (no libm),
  single-threaded, no allocation.  `cc -std=c99 -pedantic -Wall -Wextra -Werror` clean.
* Owner: bt agent.  Tests: `tests/host/bt/run.sh` (links it with the guest HCI
  core), `tests/host/bt/qemu_bt.py` (serves the PV rings from Python via ctypes).

## Bridge integration

```c
#include "bt_sim.h"
/* host initialises czpv_bt.h2g.size = czpv_bt.g2h.size = CZPV_BT_RING_BYTES and
 * sets CZPV_F_BT in host_features (the guest refuses to power BT on otherwise) */
every 1-5 ms (poll loop):
    powered = czpv_bt.powered;
    if (powered && !was_powered) { bt_sim_reset(); drop any pending h2g bytes; }
    was_powered = powered;
    if (!powered) { discard g2h bytes; return; }        /* radio off: nothing runs */
    n = read g2h ring;  bt_sim_input(buf, n);             /* any chunking is fine */
    bt_sim_tick(now_ms);                                  /* monotonic ms */
    n = bt_sim_output(buf, free space in h2g);  write h2g ring;
```
`bt_sim_output()` only returns what you ask for; unread bytes stay queued
(256 KiB internal FIFO).  The guest discards stale h2g bytes when it powers on
(it sets `h2g.tail = h2g.head`), then waits 30 ms before its first HCI command.

## What it simulates

Controller: Broadcom-like BT 4.2 dual mode (manufacturer 15, LMP subversion
0x410C = BCM43430B0/CYW43436), BD_ADDR `B8:27:EB:C2:0B:07` (changeable with the
Broadcom Write BD_ADDR VSC), ACL 8 x 1021, LE 8 x 251, honours the event masks,
answers every command the guest stack sends (unknown opcodes: Command Complete
status 0x01 Unknown HCI Command, counted in `stats.unknown_cmds`), Broadcom
patchram/baud/sleep VSCs are accepted.

| Device | Address | Radio | Pairing (IO cap) | Notes |
|---|---|---|---|---|
| CZ Headphones | 0C:A6:94:11:22:33 | BR/EDR, EIR name, RSSI -48 | NoInputNoOutput: just works | A2DP SBC sink (AVDTP, also as initiator), decodes the stream (SBC, AAC); AVRCP volume and buttons; HFP microphone: a 600 Hz tone |
| BT Keyboard | 04:52:C7:AA:BB:CC | BR/EDR, no EIR, RSSI -62 | KeyboardOnly: passkey entry, the "user" types it after 0.4 s | name only via Remote Name Request; HID keyboard + mouse |
| LE Keyboard | F4:3E:9D:77:88:99 (random static) | LE only | just works or passkey, legacy or Secure Connections (`bt_sim_le_mode`) | HID over GATT keyboard + mouse; advertises after `bt_sim_remote_connect("LE")` |
| Pixel Phone | 3C:28:6D:44:55:66 | dual mode: EIR + LE ADV_IND (flags 0x1A, appearance 0x0040) + SCAN_RSP name | DisplayYesNo: numeric comparison | can connect to us: `bt_sim_remote_connect("Pixel")` |

Inquiry results arrive 0.3 s, 0.75 s, 1.2 s after HCI_Inquiry (extended inquiry
results if inquiry mode 2); LE adverts every 250 ms while scanning.  Remote
devices remember link keys across `bt_sim_reset()` (like real headphones);
`bt_sim_factory_reset()` makes them forget.  Unknown addresses: page timeout
after 0.8 s.

## Extras for the emulator UI

* `bt_sim_audio_read(pcm, max_frames)`: PCM (interleaved S16, `stats.sbc_rate`
  Hz, `stats.sbc_channels`) decoded from the guest's A2DP stream to the
  "CZ Headphones" - play it on the host while `stats.a2dp_state == 3` and the
  emulator has working Bluetooth headphones.
* `bt_sim_get_stats()`: commands/events, paired/connected device masks, A2DP state
  and SBC frame counters (good for a status line or tests).
* `bt_sim_remote_connect(name_prefix)`: a remote device pages us (needs `bt on`
  and page scan; unpaired devices also need `bt discoverable on`).
* `bt_sim_hp_setup(start)`, `bt_sim_hp_drop()`, `bt_sim_hp_key(op)`, `bt_sim_hp_volume(v)`,
  `bt_sim_hp_state(&volume, &status)`: the headphones set the stream up, lose the link,
  press a button, change their volume; what they were told.
* `bt_sim_hid_report(name, rep, n)`, `bt_sim_hid_leds(name)`, `bt_sim_link_drop(name, reason)`: use the keyboards.
* `bt_sim_set_logger(fn)`: one line per notable event ("CZ Headphones paired").
