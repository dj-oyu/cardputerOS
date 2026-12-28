# usb: USB device stack (gadget core, mass storage, serial console, emulator UDC)

Owner paths: `services/usb/**`, `drivers/pv/pv_udc.c`, `struct czpv_usb` in `include/cz/pv.h`,
`tools/emu/usbhost.py` (+ the `usb` hooks in `tools/emu/czrun.py`), `tests/host/usb/**`,
`tests/integration/test_usb.py`. Contracts: `include/cz/usb_udc.h` (controller drivers <-> gadget),
`include/cz/usb_msc.h` (mass storage API used by `services/update` / `apps/usb`),
`include/cz/usb_console.h` (USB serial console).

With the Host/Slave switch in **Slave**, the CM0's USB OTG port is the right USB-C port. CardputerOS is
then a USB 2.0 mass-storage device that exports the whole SD card (`sd0`, MBR included). The PC
mounts the FAT partition, the user copies an update package to it and ejects, and the OS installs the
package (`services/update`). Or it is a **USB serial port** with a shell on it (CDC ACM, see below):
`tools/czterm.py` on the PC runs commands, fetches logs, uploads files and installs kernels with a
trial boot, without touching the SD card. One function at a time: the USB drive pauses the console.
With the switch on **Host** the port belongs to the board's USB hub instead (wired LAN, USB-A): the
USB host stack takes the controller and the device functions here return `-EBUSY`. See
[usb-host.md](usb-host.md).

## Files
| File | What |
|---|---|
| `services/usb/udc.c` | UDC dispatcher: `cz_udc_register_driver` (the first driver wins), `cz_udc_*` wrappers, `cz_udc_present()` |
| `services/usb/gadget.c` | Gadget core: descriptors, chapter 9 requests, class request routing to the function |
| `services/usb/msc.c` | Mass storage function: Bulk-Only Transport + SCSI over a `cz_blockdev`, `cz_usb_msc_*` API |
| `services/usb/acm.c` | Serial console function: CDC ACM, a shell session per port open, `cz_usb_console_*` API |
| `services/shell/cmd_xfer.c` | `recv PATH SIZE [SHA256]`: binary upload over any shell tty |
| `tools/czterm.py` | PC side of the console: `run`, `get`, `logs`, `put`, `update`, `shot` (screenshot as PNG, via `screenshot` + `hexdump -C`), `shell`, `ports`. On Windows the driver keeps 16 KiB and loses packets without an error when a program reads too slowly, so the receiver must do nothing slow between two reads |
| `services/usb/cmd_usbmsc.c` | `usbmsc` shell command (debug) |
| `services/usb/usb_priv.h` | IDs, chapter 9 constants, `usbg_func_t` (gadget <-> function) |
| `drivers/pv/pv_udc.c` | `cz_udc_driver_t` "pv": the device port of the emulator (message rings in the PV window) |
| `drivers/usb/` | `cz_udc_driver_t` "dwc2": the real controller (owned by the drivers/usb agent) |
| `tools/emu/usbhost.py` | Emulated PC: USB host, enumeration, BOT/SCSI client, FAT copy through mtools |
| `tests/host/usb/` | `run.sh`: gadget + MSC on the host against a packet-level fake UDC and a RAM disk |
| `tests/integration/test_usb.py` | QEMU tests `usb.msc`, `usb.msc_bus`, `usb.acm` |

## Device
| Item | Value |
|---|---|
| VID:PID | `1209:0001` (pid.codes *test* PID; get a real PID allocated before a public release) |
| bcdUSB / bcdDevice | 0x0200 / from `cz_version_string()` ("0.1" -> 0x0010) |
| Strings | Manufacturer "CardputerOS", Product "Cardputer Zero", Serial: SD card CID (MID, OID, PSN, date as hex), else board serial (16 hex digits), else `000000000001` |
| Configuration | 1 configuration, self-powered (0xC0), 100 mA; interface 0: class 08/06/50 (mass storage, SCSI transparent, bulk-only) |
| Endpoints | EP0 64 bytes; bulk IN 0x81 and bulk OUT 0x01, 512 (high speed) / 64 (full speed) |
| Other | Device qualifier + other-speed configuration; GET_STATUS, CLEAR/SET_FEATURE(ENDPOINT_HALT), GET/SET_CONFIGURATION, GET/SET_INTERFACE (alt 0); remote wakeup / test mode / SYNCH_FRAME stall |
| Class requests | Bulk-Only Mass Storage Reset (0xFF), Get Max LUN (0xFE) -> 0 |
| INQUIRY | removable, SPC-2; vendor `CardptOS` (T10 vendor IDs are 8 characters: "CardputerOS" does not fit), product "Cardputer Zero", revision from the version |

## Mass storage (`cz/usb_msc.h`)
```
cz_usb_msc_start("sd0", read_only) -> 0 / -ENODEV (no controller, no device, not 512 B blocks) / -EBUSY
cz_usb_msc_wait(seen_seq, timeout_ms)  -> new state_seq, -ETIMEDOUT
cz_usb_msc_info(&info)  cz_usb_msc_stop()
```
States: `OFF` -> `WAITING` (pull-up on, no host) -> `CONNECTED` (host set the configuration) ->
`EJECTED` (START STOP UNIT LoEj=1 Start=0, or SET_CONFIGURATION 0) / `DISCONNECTED` (cable out, bus
gone) ; `ERROR` when the controller cannot start. A LoEj=1 Start=1 (load) goes back to `CONNECTED`.
Eject and load are published after the host has fetched the command's CSW, so a caller that stops the
drive as soon as it sees `EJECTED` does not pull the device off the bus before the host gets the
status of its eject.

The caller must make sure nobody else writes the card while it is exported (`usbmsc start -f`, the
update app: sync + unmount `/sd`, remount after stop). The block device is synced on SYNCHRONIZE
CACHE, START STOP UNIT (stop / eject), SET_CONFIGURATION 0, disconnect and stop.

SCSI: INQUIRY, TEST UNIT READY, REQUEST SENSE (fixed format, with the failing LBA in INFORMATION for
read/write/range errors), READ CAPACITY (10) and (16), READ / WRITE (10) (12) (16), MODE SENSE (6) and
(10) (pages 0x08 caching and 0x3F; WP bit when read-only), PREVENT ALLOW MEDIUM REMOVAL (eject refused
with MEDIUM REMOVAL PREVENTED while prevented), START STOP UNIT, READ FORMAT CAPACITIES, SYNCHRONIZE
CACHE (10) (16), VERIFY (10) (BYTCHK=0: reads the range). Anything else: ILLEGAL REQUEST / INVALID
COMMAND + failed CSW. After eject every media command fails with NOT READY / MEDIUM NOT PRESENT.

Bulk-Only Transport, as in the spec and Linux `f_mass_storage`:
* 13 cases: the device intent (from the CDB) is compared with the host's (`dCBWDataTransferLength`,
  direction). Hi > Di: send the data, end with a short packet / ZLP (residue = difference). Hi > Dn and
  failed IN commands: STALL bulk IN. Ho > Do / Ho > Dn: the OUT data is received and dropped (no OUT
  stall: avoids the Linux host race with a halted OUT pipe). Hn < Di/Do, Hi <> Do, Ho <> Di, Hi < Di,
  Ho < Do: phase error (status 2).
* A CBW that is not 31 bytes with the `USBC` signature, or has LUN != 0, reserved flag bits or a CB
  length of 0 / > 16, wedges the device: both bulk endpoints stall and CLEAR_FEATURE is ignored until
  a Bulk-Only Mass Storage Reset (Reset Recovery).
* READ/WRITE are streamed through two 64 KiB buffers (one in the controller while the other is in the
  block device); a short OUT data stage ends the transfer (residue = bytes not written).
* Block device read error: IN stalls after the good data, sense MEDIUM ERROR / UNRECOVERED READ ERROR
  with the LBA. Write error: the rest of the data is received and dropped, sense WRITE ERROR.

### Eject: what the PC sends
| Host | Action | Commands | State |
|---|---|---|---|
| macOS | Finder eject / `diskutil eject` | SYNCHRONIZE CACHE, PREVENT ALLOW(0), START STOP UNIT LoEj=1 | `EJECTED` |
| Linux | `eject /dev/sdX`, GNOME/KDE "Eject" (udisks) | SYNCHRONIZE CACHE, ALLOW, START STOP UNIT LoEj=1 | `EJECTED` |
| Linux | `udisksctl power-off` | SYNCHRONIZE CACHE, START STOP UNIT Start=0 (LoEj=0: flush only), then the port is deauthorized: SET_CONFIGURATION 0 | `EJECTED` (from SET_CONFIGURATION 0) |
| Windows | Explorer "Eject" | SYNCHRONIZE CACHE, START STOP UNIT LoEj=1 | `EJECTED` |
| Windows | "Safely Remove Hardware" | flush; may only stop polling, no START STOP UNIT | `CONNECTED` until the cable is pulled -> `DISCONNECTED` |
| any | cable pulled without eject | - | `DISCONNECTED` (the card was synced; the FAT may be inconsistent if the PC was still writing) |

The update flow should accept `EJECTED` and `DISCONNECTED` (then verify the package, which it does).

## Serial console (`cz/usb_console.h`)
`usb console on` (persists `usb.console=1`; at boot a short thread starts it after the power trim),
`usb console off`, `usb console` / `usb status`. Descriptors: device class 0x02; interface 0
communication 02/02/01 with header 1.10, call management (none), ACM (line coding + control line
state), union 0 -> 1, interrupt IN 0x82 (16 bytes, 16 ms) for SERIAL_STATE; interface 1 data 0x0A with
bulk IN 0x81 / OUT 0x01 (512 / 64). macOS, Linux and Windows 10+ bind their built-in drivers. The
port is identified by its USB ID and product name (1209:0001 "Cardputer Zero"; serial `CZ` + board
serial): `czterm.py` never opens another board's `/dev/cu.usbmodem*`.

* **Sessions**: DTR on (the PC opens the port) or the first byte received starts a shell thread
  `usbsh` on a per-session tty. DTR off, bus reset, unplug, `usb console off` or the USB drive close
  it: its reads return `-CZ_ECLOSED`, its output is dropped. A session stuck in a command is left
  behind; the next open gets a fresh one (`usb console` counts sessions).
* **A fresh start on every open.** DTR on throws away the output the last session left unread
  (counted in `tx_dropped`) and cancels its IN request. The new session's output then always goes
  out first, alone, in a new request.
  * Why: once on the device (HW_BRINGUP run 22) the console's output stopped for good. Commands
    still ran, nothing was logged, and only a cable replug (bus reset) helped. An IN request that
    never completed explains exactly that, and a re-open now recovers from it.
  * The first write a session drops because the PC did not read for 2 s logs a warning. The warning
    says how long the IN request has been queued, so a request that never completes shows in the
    log.
* **Data path**: one 4 KiB OUT request is queued while the 16 KiB RX ring has room, else the device
  NAKs (flow control: nothing is lost when the shell is busy). Output goes through a 16 KiB TX ring and
  one IN request of up to 4 KiB with a ZLP on exact multiples of maxpacket. A writer waits up to 2 s
  for a PC that does not read, then drops (counted as `tx_dropped`), so an unread port never wedges a
  command. Before dropping, a writer whose IN request is still in flight cancels it once
  (`cz_udc_ep_dequeue`) and sends the rest again (`tx_restarts`, logged): on the device an IN
  transfer got lost when the firmware left its boot turbo (`initial_turbo`, about 10 s after power-on:
  ARM 1000 -> 600 MHz, SDRAM 450 -> 400 MHz), and the console then stayed silent until a reboot. The
  bytes of the cancelled request may arrive short or twice, so a binary transfer running at that
  moment is damaged; the console itself goes on. SET_LINE_CODING is stored and echoed (the baud rate means nothing on USB).
* **USB drive**: `cz_usb_msc_start` calls `usbg_port_hook(true)` (set by acm.c): the console stops
  (`paused`) and resumes when the drive stops. `dwc2 probe` refuses while a function runs.
* **Upload**: `recv PATH SIZE [SHA256]` prints `recv: ready for N bytes`, reads exactly N raw bytes
  (type-ahead first, `cz_tty_read_raw`), writes `PATH.part`, checks the SHA-256, renames: `recv: OK
  <sha256> ...` or `recv: FAILED <why>` (10 s without data aborts; the part file is removed).
* **czterm.py**: `run LINE` appends `; echo -e "\x23\x23CZEND $?\x23\x23"` and returns the output
  and the exit status; `update kernel8.img` builds a `.czu`, uploads it, `update apply` (tryboot),
  waits for the port to come back, checks the running build id and waits for the commit.
  Emulator: `python3 tools/emu/usbhost.py serial --link /tmp/cz.pty` bridges the PV port to a pty
  (follows reboots), then `czterm.py --port /tmp/cz.pty ...`.
* Battery: the controller stays powered while the console runs; `usb.console=0` (default) leaves it
  off until `usb console on`.

## Controller drivers (`cz/usb_udc.h`)
`services/usb` uses whatever controller registered first (`cz_udc_present()` is false without one, and
`cz_usb_msc_start()` then returns -ENODEV). Callbacks (setup, reset, disconnect, request completion)
come from one driver thread, never from an IRQ. Additions made to the contract (additive only):
`CZ_ESHUTDOWN` / `CZ_ECANCELED` defined there (they were used but not defined), and
`cz_udc_set_configured(bool)` (forwards to the driver's optional `set_configured`). The gadget core
relies on: requests queued on ep0 only during a data stage; `ep_set_halt(IN)` is never called with
requests queued (drivers may return -EAGAIN like Linux); `zero` = finish with a ZLP if the length is a
multiple of maxpacket.

## Emulator: PV USB device port
`drivers/pv/pv_udc.c` registers the "pv" UDC when `cz_platform() == CZ_PLATFORM_EMU` and the host
advertises `CZPV_F_USB` (czrun does, via `usbhost.pv_init`). Shared state `struct czpv_usb` at
`CZPV_OFF_USB` and two 128 KiB message rings (`CZPV_OFF_USB_H2G`, `CZPV_OFF_USB_G2H`); the format is
documented next to the struct in `include/cz/pv.h`:
* Messages: 16-byte header (type, ep, flags, len, tag, arg) + payload, padded to 16 bytes, published
  by one head update; max payload 32 KiB. Packetisation is implicit: n bytes = n/maxpacket full packets
  plus a short packet if n % maxpacket != 0 (n = 0: a ZLP).
* Connect: the guest sets `pullup` and `++session` (soft-connect); with `vbus` the host drops stale
  guest output and sends H_RESET(speed). Control: H_SETUP (+ OUT data) -> G_CTRL_DONE (ACK/STALL + IN
  data); SET_ADDRESS is answered by the driver.
* Bulk OUT is credit based so data never waits in the ring: every queued OUT request is announced
  (G_OUT_READY tag, size); the host sends H_OUT bursts for the oldest credit and gets one G_OUT_ACK per
  burst (bytes accepted, STALL / CANCELLED / BABBLE). Bulk IN is token based: H_IN(tag, max) is one
  host transfer, answered by G_IN_DATA messages, the last flagged END (short packet, ZLP, max reached,
  STALL). G_HALT reports halt changes.
* The driver runs a worker thread ("usb-pv") only while started: it polls the ring hot (100 us) while
  traffic flows and sleeps on a wait queue otherwise; a 10 ms timer wakes it when the host wrote
  something. Completion callbacks run in that thread.

`tools/emu/usbhost.py` is the PC: `UsbHost(mm)` with `connect()` (enumerate + validate every
descriptor, SET_CONFIGURATION, Get Max LUN, INQUIRY/TUR/READ CAPACITY/MODE SENSE/READ FORMAT
CAPACITIES), `read/write/sync/eject`, BOT with stall handling and Reset Recovery, and PC-style file
helpers: `pc_copy()` reads the boot sector, FATs and all directories over USB into a sparse local
image of the partition, runs `mcopy`, and writes back only changed sectors plus newly allocated
clusters (WRITE(10) of up to 128 KiB), then SYNCHRONIZE CACHE; `pc_read()` / `pc_list()` read files.
czrun script verbs: `usb connect [hs|fs]`, `usb copy HOST PATH`, `usb read PATH HOST`, `usb ls`,
`usb eject`, `usb sync`, `usb info`, `usb bench [MiB]`, `usb disconnect`.

Example (manual):
```
python3 tools/emu/czrun.py --sd build/x/sd.img --timeout 60 --run "wait boot complete
serial usbmsc start -f\n
waitnew connect the PC
usb connect
usb copy update.czu /update.czu
usb eject
serial usbmsc stop\n
waitnew mounted again"
```

## Shell
`usb console [on|off]` (serial console), `recv` (upload), `usbmsc start [-f] [dev] [ro]` (default `sd0`; refuses while `/sd` is mounted unless `-f`, which syncs
and unmounts it), `usbmsc stop` (remounts `/sd` if start unmounted it), `usbmsc status` (state,
controller, speed, medium, traffic, bus counters), `usbmsc wait [s]` (prints state changes).

## Tests
* `tests/host/usb/run.sh` (host cc, ASan/UBSan): 225 checks: dispatcher without a driver, double
  registration, enumeration at HS and FS (all descriptors, strings, serial from CID or board serial),
  chapter 9 requests, every SCSI command, the BOT cases 2-5, 7-11, 13, short OUT data, CB shorter than
  the command, invalid CBWs (6 kinds) + wedge + reset recovery, reset in the middle of a 1 MiB read,
  block device read/write errors -> sense + LBA, eject/load/prevent/state machine (incl. state published
  after the CSW), disconnect/replug/deconfigure, read-only export, 1 MiB transfers, fake-UDC contract
  violations (e.g. IN halt with queued requests).
* `python3 tests/integration/run_all.py -B build/x -k usb`:
  `usb.msc` boots, `usbmsc start -f`, enumerates at high speed, checks INQUIRY, READ CAPACITY (= image
  size), LBA 0 (= the image's MBR), copies a 3 MB random file like a PC, reads it back over USB, ejects
  (guest: `ejected`, TUR: MEDIUM NOT PRESENT), `usbmsc stop` remounts, the guest's `stat`/`hexdump` and
  mtools on the image see the same file. `usb.msc_bus`: full speed + read-only (WP bit, WRITE -> DATA
  PROTECT), invalid CBW wedge + Reset Recovery over the PV path, unplug/replug at high speed,
  SET_CONFIGURATION 0 -> ejected. `update.update_usb_copy` (services/update) uses the same verbs.
* `tests/host/usb_stack/run.sh` `t_acm`: the console over the real DWC2 driver + register model:
  descriptors (HS/FS/other speed), interrupt EP on its own TX FIFO, SET/GET_LINE_CODING (ep0 OUT data
  stage), SERIAL_STATE, short / ZLP / ring-overflow writes in order, RX flow control (NAK, nothing lost),
  DTR off/on, output left unread dropped at the next DTR on (its IN request cancelled, the new
  session's output alone), bus reset, USB drive pause/resume, stop powers the controller off; UDC
  contract checked.
* `usb.acm` (QEMU): `usb console on`, enumeration, commands + exit status, `recv` 200 KB (all byte
  values) + checksum refusal, stuck session replaced on reopen, USB drive pause/resume, full speed.
* Throughput in QEMU: ~6.5 MB/s read, ~6.8 MB/s write: the QEMU SD card model is the limit (SDHOST DMA
  5-7.7 MB/s, see storage.md), not the PV link.

## Hardware bring-up checklist
Run on the device with macOS (HW_BRINGUP run 41): 1-5 and 9, with 7.3 MiB/s write and 13.7 MiB/s read, 0 errors.
That run was started from the shell (`usb drive`); the user confirmed *Connect to PC* in the USB app, and Windows.
Not run yet: 6-8, Linux, a full-speed port, and installing the copied package.

1. Switch in Slave, cable to a PC, `usbmsc start -f`: `usbmsc status` shows controller `dwc2`, state
   `connected`, speed high speed. If not: `usbmsc status` bus counters (resets, setups), the dwc2 log.
2. Enumeration: macOS `system_profiler SPUSBDataType`, Linux `lsusb -v -d 1209:0001` + `dmesg`, Windows
   Device Manager: name "Cardputer Zero", serial = SD CID, no "device descriptor request failed",
   high speed (480 Mb/s), also on a USB 1.1 hub / full-speed port.
3. Mount: the FAT partition appears (macOS Finder, Windows Explorer drive letter, Linux automount);
   no "repair this drive" prompt; `usbmsc status` errors = 0 after mounting (unknown commands like
   0xA1 ATA pass-through, LOG SENSE are expected to fail and are counted).
4. Copy speed: copy a 100 MB file, compare with the card in a card reader (expect 10-20 MB/s at high
   speed, bounded by the SD bus and the 64 KiB double buffering).
5. Eject from each OS (table above) -> `EJECTED`; update package installs; `/sd` remounts.
6. Pull the cable mid-copy -> `DISCONNECTED`, no hang; `usbmsc stop` works; the card is consistent
   (`fsck`/`chkdsk` on the PC).
7. Read-only export (`usbmsc start -f sd0 ro`): the OS mounts read-only, writes are refused.
8. Suspend: the PC sleeps with the device plugged in; resume; device still works.
9. Serial console: `usb console on`; `python3 tools/czterm.py ports` lists the port; `czterm.py run
   version`; `czterm.py put` of a 1 MB file (speed, SHA-256); `czterm.py update` (tryboot + commit);
   close/reopen the port; `usb drive` from the screen pauses it, it comes back after the eject.
