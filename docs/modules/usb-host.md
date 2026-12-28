# usb-host: USB host mode (hub, wired LAN, USB-A)

Owner paths: `drivers/usb/dwc2_host.c`, `drivers/usb/usbh/**`, `include/cz/usb_host.h`,
`tests/host/usb_host/**`, `tests/integration/test_usbhost.py`, this file.

With the Host/Slave switch on **Host** (green LED on), the CM0's USB port is wired to the board's
USB 2.0 hub. CardputerOS then runs the same DWC_otg core as a **USB host**. The hub's ports carry
the wired LAN chip, the USB-A port, the left USB-C port and the HAT connector. This module holds
the host controller driver, the role manager that hands the core between host and device mode,
the enumeration / hub stack, and the class drivers: **CDC ECM** (USB Ethernet; the board's wired
LAN uses it, and so does any ECM adapter) and **HID**: keyboards and pointing devices (mice,
trackballs, tablets) on the USB-A or USB-C port, through the hub's transaction translator.

## Hardware (schematic V0.6.1)
| Item | Value |
|---|---|
| Switch | `USB_SW` drives the FSW7227 mux (CM0 USB to the hub on Host, to the right USB-C on Slave) and Q4, which grounds the CM0's `USB_OTG` ID pin on Host. No GPIO or expander pin reads the switch, and **the ID pin is not usable**: on the device `GOTGCTL.ConIDSts` read high on Host and, on Slave, high at power-up, then low after 50 ms; with device mode forced it stays high whatever the switch says. The switch is told by the hub instead (below) |
| Hub | Genesys GL852G (USB 2.0, 4 ports, single TT), self-powered from VSYS_3V3. `RST#` = `PYG3_KB&HUB_RST` (shared with the keyboard controller's reset, m5ioe1) |
| Hub port 1 | CoreChips **SR9900A** (0fe6:9900) USB 2.0 to 100BASE-TX, RJ45. Always powered |
| Hub port 2 | USB-A (5 V always on) |
| Hub port 3 | left USB-C |
| Hub port 4 | HAT connector (P0/P1) |

SR9900A configurations: **1** = vendor protocol (RTL8152 style), **2** = standard CDC ECM. The ECM
one has interface 0 (class 02/06) with a Union descriptor (master 0, slave 1), an Ethernet descriptor
(iMACAddress = string 3, wMaxSegmentSize 1514) and an interrupt IN endpoint 0x83 (16 bytes,
bInterval 8). Interface 1 has alternate 0 with no endpoints and alternate 1 with bulk IN 0x81 and
bulk OUT 0x02, 512 bytes each. Linux binds `cdc_ether` to it as well.

## Files
| File | What |
|---|---|
| `drivers/usb/dwc2_host.c` | Host controller driver (HCD) and the role manager (switch, console hand-over), `cz_usbh_start/stop/check_switch`, `usbhost regs` dump |
| `drivers/usb/dwc2.c` | Device mode (see [usb-dwc2.md](usb-dwc2.md)). It asks the role manager before it takes the core, has it look for the hub before device mode is forced, and reports a PC that went away (weak references) |
| `drivers/usb/usbh/usbh_core.c` | "usbh" thread: enumeration, addresses, configuration choice, strings, sync helpers, driver registry, device list, removal |
| `drivers/usb/usbh/usbh_hub.c` | Hub class driver (status endpoint, port power / reset / change handling) |
| `drivers/usb/usbh/usbh_ecm.c` | CDC ECM class driver, registered as netdev `eth0`..`eth3` |
| `drivers/usb/usbh/usbh_hid.c` | HID class driver: keyboards → `cz_keyboard_hid_usage()` (drivers/input) and their lock LEDs, pointing devices → `cz_pointer_report()` (gui/ui/pointer.c), shell `hid` |
| `drivers/usb/usbh/usbh_hidparse.c` | Portable HID report descriptor parser and report decoders: pointer fields, key fields (arrays and bitmaps), LED output reports, reports → key transitions (also built by the host tests) |
| `drivers/usb/usbh/usbh_util.c` | Portable descriptor walking, string and MAC parsing (also built by the host tests) |
| `drivers/usb/usbh/usbh_cmd.c` | Shell commands `lsusb`, `usbhost` |
| `include/cz/usb_host.h` | Public API: descriptors, `cz_usbh_dev_t`, `cz_usbh_xfer_t`, submit / sync helpers, class driver registration, status |

## Roles: who owns the controller
One core, two drivers. The role manager ("usbh-role" thread, `CZ_INIT_APP`) gives it to one at a
time:

| Situation | What happens |
|---|---|
| **Switch probe** (`dwc2_switch_probe`) | Force host mode, turn on port power and wait up to 300 ms for a connection. The GL852G is always powered and connects within milliseconds on Host; on Slave the PC is a host too, so nothing connects. About 0.55 s (200 ms of it logs the ID pin for diagnosis) |
| Boot, switch on Host | The role thread powers the core, runs the switch probe and starts host mode |
| Boot, switch on Slave, `usb.console=0` | The switch probe, then the core is powered off again (0 cost while idle) |
| Boot with `usb.console=1` | The console's own start (dwc2.c) runs the switch probe before it forces device mode. On Host it returns `-EBUSY` and tells the role manager, which starts host mode |
| Slave → Host while the console runs | The PC is gone and the hub is no PC: the device core sees suspend (or a disconnect) and reports it. The role thread waits 1 s; if the device side is still idle (not a USB drive session), it stops the console and starts host mode. Without a hub on the root port within 3 s the port goes back to the device side (`USB switch: Host (hub connected after N ms)` otherwise). 500 ms was too short on the device: twice the hub was not there yet and the flip was missed for good. On the device: about 8 s from the flip to an address (1 s wait, enumeration 0.4 s, the SR9900A's link negotiation 3.5 s, DHCP 2 s) |
| PC asleep, cable pulled (console on, Slave) | The same path: it finds no hub and restarts the console. A sleeping PC sees the device leave and come back once |
| Host → Slave | The hub disappears from the root port. The host stops and the console comes back if it was on, or if `usb.console=1` (under 1.1 s on the device) |
| Slave → Host with the console off, or on without a PC | **Not noticed**: the core is powered off, or the device side has no PC to lose, and no pin reads the switch. Run `usbhost check` (it stops a console that no PC uses, looks for the hub and goes back without one) or `usbhost start`, or reboot. On the device (run 23): 15 s after the flip host mode was still off; `usbhost check` then found the hub, and `eth0` had a link and an address 8 s later |
| `usb console on` / `usb drive` while host mode runs | `-EBUSY`: "the controller is in host mode" |
| Emulator | QEMU's DWC2 is host-only and the device side is the PV UDC. The host stack starts at boot and stays on only if QEMU has a USB device (`-device usb-...`) |

`usb.host=0` keeps host mode off at boot. `usbhost start` still works.

## Controller (dwc2_host.c)
* **Buffer DMA mode** (GAHBCFG.DMAEn, INCR4 bursts). Every channel has a 16 KiB bounce buffer from
  `cz_dma_alloc()` (non-cacheable, bus addresses `CZ_PHYS_TO_BUS`), so callers may pass any buffer.
  FIFOs as Linux on BCM2835: RX 774, non-periodic TX 256, periodic TX 512 words.
* **NAK retry in hardware.** Bulk and control channels stay enabled while the device NAKs. There are
  no CPU interrupts until data or an error arrives. An idle Ethernet link costs **no wakeups**.
* **Interrupt endpoints run as bulk-type channels.** A periodic schedule would need SOF interrupts
  (8000/s) or a timer per bInterval. Without one, a hub's status endpoint or ECM notifications cost
  nothing until something changes. Drivers must not resubmit an interrupt IN that completes every
  time: the ECM driver rate-limits it (below).
* **One transfer per endpoint at a time**, to keep the data toggle in order. Others wait in a queue
  for a channel. IN transfers that may wait forever (bulk / interrupt IN) never take the last 2 free
  channels: control transfers (enumeration) always get one.
* Errors: XactErr / data toggle / frame overrun retry 3 times, keeping the packets already done.
  STALL ends with `-CZ_EPIPE`, babble with `-CZ_EOVERFLOW`, AHB error with `-CZ_EIO`.
* IRQ: the handler masks the interrupt line and wakes the "usbh-hc" worker. The worker services the
  core, runs completions (thread context) and unmasks the line. QEMU's DWC2 does not lower its line
  for GAHBCFG.GlblIntrMsk, so the line is masked at the interrupt controller.
* Mode: host mode is always forced (GUSBCFG.ForceHstMode, then up to 100 ms for GINTSTS.CurMod):
  the ID pin cannot be trusted (see Hardware).
* Root port: 50 ms reset, speed from HPRT0, HFIR for 60 MHz UTMI. `stop` aborts every transfer
  (`-CZ_ESHUTDOWN`), runs the drivers' `disconnect`, releases the IRQ and powers the USB domain off.
* **Split transactions.** A full- or low-speed device behind the high-speed hub (every mouse and
  keyboard on the Cardputer's ports) talks through the hub's transaction translator (TT). Every
  transfer, interrupt ones included, runs as a **non-periodic** split, one packet at a time:
  * HCSPLT names the TT: the nearest high-speed hub above the device, and the port on it that
    leads to the device. XactPos is "all".
  * The start split (SSPLIT) carries the token (and OUT data). The TT ACKs it, and the core halts
    the channel. Complete splits (CSPLIT, no data for OUT) then fetch the answer.
  * NYET (the TT has no answer yet) sends the CSPLIT again: at once 4 times, then 1 ms apart. After
    200 NYETs the TT counts as stuck: one error, and the transfer starts over.
  * NAK (the device has nothing) starts over with a new SSPLIT. Control IN starts again at once.
    Interrupt / bulk IN wait the transfer's `interval_ms` (default 8), doubled for every second the
    device keeps NAKing, up to `interval_max_ms`. Other transfers retry 3 times at once, then 1 ms
    apart.
  * XactErr / data toggle error / frame overrun: start over after 1 ms, at most 3 times. STALL
    and babble end the transfer.
  * Interrupt endpoints tell the TT "bulk" (full speed) or "control" (low speed: there is no bulk
    at low speed). The device's bus sees the same tokens.
  * Non-periodic splits have no microframe deadlines (the TT keeps the answer until the CSPLIT),
    which the cooperative worker could not meet for periodic ones.
  * The delays use a one-shot timer per channel; its callback wakes the worker, which programs the
    channel.
  * **Between two polls a split IN holds no channel.** It waits at the head of the queue, with one timer for
    all of them. The core has 8 channels, and two hubs, the LAN chip, a mouse receiver (3 endpoints) and a
    keyboard (2) already wait on 8 endpoints: when each kept its channel, the last ones were never asked.
    Split INs may take all but one free channel, since they give it back within a millisecond or so.
  * Cost: an idle split IN polls once per `interval_max_ms`, 2–3 interrupts per poll. High-speed
    devices keep the hardware NAK retry (no CPU).
  * Isochronous transfers are not supported.

## Stack (usbh_core.c, usbh_hub.c)
* Enumeration runs in the "usbh" thread: a 100 ms debounce, then a port reset. Next come
  GET_DESCRIPTOR(8) at address 0 (3 tries), SET_ADDRESS, the full device descriptor, and every
  configuration (≤ 4 KiB). The stack picks **the first configuration a registered driver matches**
  (that is why the SR9900A ends up in configuration 2), else configuration 1. Then come the strings
  (manufacturer, product, serial) and SET_CONFIGURATION. Drivers are offered each interface
  (alternate 0) in order; a driver may claim more (`cz_usbh_claim_intf`).
* Class drivers: `cz_usbh_register_driver({ name, match, probe, disconnect })`. `match` must not do
  I/O. `probe` runs in the "usbh" thread and may use the synchronous helpers (`cz_usbh_control`,
  `cz_usbh_bulk`, `cz_usbh_set_interface`, `cz_usbh_clear_halt`, `cz_usbh_get_string`).
  Completions of `cz_usbh_submit` run in the "usbh-hc" worker: no blocking there. On unplug,
  every transfer completes with `-CZ_ESHUTDOWN` before `disconnect` runs.
* Hub driver: powers all ports and keeps its status endpoint queued. On a change it clears the
  change bits, removes the child on disconnect, and resets the port and enumerates on connect.
  Children are removed before their hub.

## CDC ECM (usbh_ecm.c)
* Netdev `ethN` (N = slot 0..3). The slot is kept by MAC address: the same adapter comes back as the
  same `ethN` after unplug, switch flips or `usbhost stop/start`. `cz_netdev_t.wired = true`.
* MAC from the iMACAddress string. If it is missing or invalid, a stable locally administered one
  (02:CE:…) is made from the serial number.
* Probe: SET_INTERFACE(data, 0) then (data, alt with the bulk endpoints), then
  SET_ETHERNET_PACKET_FILTER (directed + broadcast + all multicast).
* Data: one Ethernet frame per bulk transfer. 2 RX transfers of 2048 bytes stay queued. TX copies
  into one of 8 buffers, pads runts to 60 bytes and adds a ZLP after a multiple of wMaxPacketSize
  (all 8 in flight: it waits up to 50 ms for one in the net thread, then drops with `-CZ_EBUSY`;
  `usbhost` shows "tx full N (dropped D)"). A stalled bulk IN gets CLEAR_FEATURE(ENDPOINT_HALT); other
  RX errors retry after 100 ms (no tight loop).
* Link: NETWORK_CONNECTION notifications; SPEED_CHANGE is shown by `usbhost`. Without a notification
  within 1 s, the link is assumed up. Every valid notification is applied. The interrupt endpoint
  has no bInterval pacing (see the controller), and the SR9900A (like QEMU's usb-net) answers
  **every** poll with the current state: NETWORK_CONNECTION and SPEED_CHANGE in turn. After 4
  immediate answers (< 20 ms) in a row the next poll waits 50 ms, doubling up to 1 s, so such an
  adapter is asked once a second and a cable change shows within 1 s. An answer that took its
  time resets the pacing. The first 16 distinct notifications are logged (debug).
  The SR9900A reports link down for the first 3.5 s while its PHY negotiates: repeated "down" is
  normal, not a fault.
* Default route: net/core prefers a wired interface with link and address over WiFi
  ([net.md](net.md)). The home screen shows "Wired LAN" with a network icon. The status bar shows a
  small network icon while the default route is wired.

## HID keyboards and pointing devices (usbh_hid.c, usbh_hidparse.c)
* Binds HID interfaces (up to 8). `probe` reads the report descriptor (GET_DESCRIPTOR 0x22,
  ≤ 1 KiB) and parses it twice. Both parsers keep the global items (with push / pop) and the local
  usages:
  * **Pointer**: the first Mouse or Pointer application collection with X and Y: buttons 1–8, X, Y,
    the wheel and AC Pan, as bit offsets in one report (one report ID). Relative X / Y make a mouse,
    absolute ones a tablet (scaled to 0..32767).
  * **Keys**: the input fields of the Keyboard, Keypad and Consumer Control application collections
    whose usages are on the keyboard (7) or consumer (0x0C) page, up to 24 fields in any reports:
    arrays (a boot keyboard's 6 keys, a consumer array of 16-bit usages) and runs of variables
    (modifier bits, n-key-rollover bitmaps, media key bits; consecutive usages are merged). Also the
    LED page (8) output field: the bits of Num, Caps and Scroll Lock and their report ID.
  * An interface with neither is left to others (`-ENODEV`): a UPS, a vendor interface. One with
    both (a combo receiver) is a keyboard and a mouse.
* A boot keyboard or boot mouse whose descriptor gives nothing is switched to the boot protocol
  (SET_PROTOCOL 0: modifiers + 6 keys + LEDs; buttons, X, Y, wheel). SET_IDLE(0) asks for reports
  on change only (a STALL is fine): a keyboard does not resend held keys, drivers/input repeats
  them.
* One interrupt IN transfer stays queued (the largest input report, ≤ 64 bytes), and is queued
  again after each report. Errors retry after 100 ms, at most 8 in a row.
  * Pointer reports go to `cz_pointer_report()`.
  * Key reports become transitions (`usbh_hid_keys_report`): the keys held now, per report ID,
    against the previous report of that ID. Releases come first, then modifier presses, then the
    other presses, so Shift + A in one report types `A`. A boot keyboard's "too many keys" report
    (ErrorRollOver) changes nothing. Each transition goes to `cz_keyboard_hid_usage()` (drivers/input,
    [input.md](input.md) "External keyboards": layout, repeat, locks).
  * On unplug (or `usbhost stop`) every key the keyboard still holds is released before
    `cz_keyboard_hid_attach(false)`.
  * The class calls are weak references: a build without the UI or drivers/input links.
* **Lock LEDs.** A state listener of drivers/input hears when Caps / Num / Scroll Lock change and
  sends SET_REPORT(Output) to every keyboard with LEDs (asynchronous, one at a time per keyboard;
  the newest state wins). `probe` sends the current state at once (Num Lock is on). A keyboard that
  STALLs it is not asked again (`hid` shows "LEDs failed").
* The HID descriptor's country code goes to drivers/input (15 = Japanese picks the JIS layout in
  auto mode).
* Polling: without a TT (QEMU, a high-speed device) the hardware NAK retry waits for the report at
  no CPU cost. Through the TT, `interval_ms` = bInterval (4..64 ms) while the mouse moves; after
  seconds without reports the controller slows down to 64 ms: about 16 polls/s while an idle mouse
  is plugged in, and the first report after a pause arrives within 64 ms.
* Attach / detach go to `cz_pointer_attach()` / `cz_keyboard_hid_attach()`; the cursor hides when
  the last pointing device goes.

## Shell
| Command | What |
|---|---|
| `lsusb [-v]` | Devices: address, VID:PID, speed, where (root or hub.port), names. `-v`: class, configuration, interfaces with the bound driver, endpoints |
| `usbhost` | Switch position, role, host state, root port, counters, ECM adapters (link, speed, frames, errors) |
| `usbhost start` / `stop` | Host mode on / off by hand (stops the console first) |
| `usbhost check` | Re-read the switch; starts host mode when it is on Host. While the console runs, only when no PC uses it |
| `usbhost regs` | Core and channel registers, queue length |
| `usbhost trace [ADDR\|show\|off]` | Record the next 96 channel interrupts (of device ADDR, or all) with HCINT, HCTSIZ, HCCHAR and SSPLIT / CSPLIT; `show` prints them. Off unless started |
| `hid [-v]` | USB keyboards and pointing devices: address, interface, endpoint, keyboard / media keys / mouse / tablet, speed, protocol, poll interval, reports, LEDs. `-v`: the transfer size, completions without data or with data nobody used, the last report's bytes; for a pointing device where X, Y, the wheel and pan are in the report (bit offset, width, signed) |

## Power
* Host mode off: USB domain off, no interrupts (as before this module).
* Host mode on, idle (link up, no traffic): NAK retry and interrupt-as-bulk run in the controller
  and SOF is never unmasked. The one periodic cost is the ECM status poll of an adapter that
  always answers (the SR9900A): one transfer per second. Measured in QEMU on the home screen:
  101.8 wakeups/s without the USB network device, 103.6/s with it.
* The USB PHY, the hub and the SR9900A stay powered while host mode runs. Suspend is not
  implemented yet; switch to Slave to save power.
* A mouse or keyboard behind the hub (split transactions) is polled by the CPU: every 4..64 ms
  while reports come, every 64 ms (2–3 interrupts) after a few idle seconds, so the first key after
  a pause arrives within 64 ms. In QEMU (no TT) a USB tablet adds nothing: 102.8 wakeups/s on the
  home screen with or without it; a usb-kbd behind a usb-hub: 101.5 IRQs/s without it, 102.4 with
  it (10 s on the home screen, the same within the noise).

## Tests
* `tests/host/usb_host/run.sh`: descriptor walking on the SR9900A's configuration 2 (interface
  boundaries, alternates, class descriptors, cut / lying lengths). Also strings, MAC parsing, hub
  port speed. Then the ECM driver bound to that configuration against a scripted controller:
  SET_INTERFACE / packet filter, MAC, `eth0` reuse, RX / TX (padding, ZLP flag, 8 buffers), stall
  recovery, error retry, the TX wait for a free buffer (sent when one frees up, dropped after
  50 ms), link notifications, the pacing of a status endpoint that always answers
  (link down for seconds, then up; alternating notifications; junk), unplug.
* `tests/host/usb_host/run.sh` also parses HID report descriptors: QEMU's usb-mouse (5 buttons,
  wheel) and usb-tablet (16-bit absolute), a keyboard + mouse combo receiver (report IDs, 16
  buttons, 12-bit X / Y, AC Pan; the keyboard's report is not the mouse's), a keyboard alone (no
  pointer), a cut descriptor, and the boot layout. Keys: the boot keyboard descriptor (QEMU's
  usb-kbd) and the boot protocol layout, reports → transitions (Shift before the key, releases,
  ErrorRollOver, duplicates, short reports, unplug), the combo receiver's keyboard (report 1, the
  mouse's report ignored), an n-key-rollover keyboard (120-key bitmap, LEDs with a report ID) with
  consumer keys as an array and as bits, LED output reports, a mouse (no keys), cut descriptors.
* `tests/host/usb_dwc2/run.sh` `test_hc.c`: dwc2_host.c's channel logic against a scripted TT
  (64 checks): HCSPLT hub / port (also through a full-speed hub), the interrupt IN poll (SSPLIT,
  ACK, CSPLIT, NYET at once then 1 ms apart, NAK → next poll after `interval_ms`, doubling to
  `interval_max_ms`, the report and the data toggle, cancel while waiting), low speed ("control"
  to the TT, errors, STALL), a GET_DESCRIPTOR control transfer through the TT (SETUP, 3 IN packets,
  status), a stuck TT, a split bulk OUT with NAKs, the unchanged high-speed path, and that device set with 8 waiting endpoints. Breaking ACK →
  CSPLIT or the back-off makes it fail.
* `tests/host/usb_dwc2/run.sh` (`t_role`): device mode refuses a core owned by the host stack;
  the switch on Host at start (switch probe, `-EBUSY`, ID event, device mode never forced); a
  flip while running (an ID pin change is only logged; the suspend is reported as a lost PC).
* `tests/integration/test_usbhost.py` (`-k usbhost`). `usbhost.lan`: QEMU `usb-hub` + `usb-net`
  (CDC ECM, slirp) → enumeration, `eth0` DHCP, default route, ping, `usbhost stop` / `start`.
  `usbhost.idle`: without a device the controller is off after boot.
  `ui.mouse` / `ui.mouse-lcd` (test_ui.py): QEMU's usb-tablet on the root port and usb-mouse behind
  a usb-hub (czrun `--mouse`) bind the HID driver and drive the desktop and the LCD
  ([gui.md](gui.md), "Mouse"). `ui.keyboard`: QEMU's usb-kbd behind a usb-hub (czrun `--usbkbd`,
  `usbkey` / `usbtype`): binding with LEDs, the events (`kbd log`), Caps Lock, repeat, the launcher,
  the Windows key, Home in the Terminal, JIS, `usbhost stop` with a key held, `usbhost start`.
  (QEMU's DWC2 asserts when a device disappears with a transfer queued, so `device_del` cannot test
  a real unplug.)
* By hand: `czrun.py --qemu-arg=-netdev --qemu-arg=user,id=u0 --qemu-arg=-device
  --qemu-arg=usb-net,netdev=u0` (QEMU adds a hub of its own), then `lsusb -v`, `usbhost`,
  `ifconfig`, `http http://10.0.2.2:PORT/...` (5 MB at about 39 MB/s in QEMU).
* `tests/hwmode/run.py` with a `-D CZ_FORCE_PLATFORM_HW` build: the switch probe finds no hub
  (Slave), host mode stays off, and `usbhost start/stop/regs` work without a device. With
  `usb-hub` + `usb-net` added to its QEMU command line, the probe finds the hub (Host) and `eth0`
  gets an address: the hardware path end to end.

## On the device (2026-12-19)
Checked with the board's GL852G and SR9900A (see "実機の記録" in [HW_BRINGUP.md](../HW_BRINGUP.md)):
the switch probe in both positions, Slave → Host with the console on and back, enumeration at high
speed (hub `05e3:0610`, 4 ports, multi TT; SR9900A configuration 2), ECM notifications, link up at
100 Mbit/s, DHCP, the default route switching to `eth0` and back to `wlan0`, ping from a PC (0 %
loss, 1.2 ms; 1500-byte frames and fragmented 4000-byte pings), TCP to the SSH server.

Throughput (100BASE-TX, a PC on the same LAN):

| Test | Result |
|---|---|
| Download, `http` of 32 MiB from the PC | **11.56 MB/s** (2.83 s; 94.7 Mbit/s, the line rate) |
| TCP echo (`tcpecho`; the PC sends 32 MiB and reads it back at the same time) | **8.0 MiB/s each way** (67 Mbit/s in both directions at once). Before the TX wait: 0.55 MiB/s, 505 frames dropped |
| Ping during the echo | 1.4 ms average, 0 % loss |
| One way, the device receives (`tcpecho 7778 discard`, 55 s, 2026-12-20) | **11.32 MiB/s** (94.9 Mbit/s); no stalls over 20 ms, the PC retransmitted nothing |
| One way, the device sends (`tcpecho 7777 source`, 55 s) | **10.61 MiB/s** (89.0 Mbit/s); no stalls, nothing retransmitted. The ECM driver waited for a free TX buffer 597,328 times and dropped nothing |

Both one-way directions reach the 100 Mbit/s line rate. The USB interrupt then fires 11,100 (receive)
and 14,600 (send) times a second.

**Current** (battery, USB unplugged, display off; [power.md](power.md)):
* host mode, link up and idle: 283 mA (246 mA with WiFi off), about 137 mA more than on Slave;
* at 11 MiB/s: 306-314 mA.

Most of it is the hub and the Ethernet chip. Idle, the CPU wakes about 11 times a second:
* 5.5 USB interrupts, for the SR9900A's notification endpoint (polled once a second) and the
  wired LAN's broadcast frames;
* 5.3 timer wakeups.

`usbh-role` did not wake at all.

Not checked yet: other ECM adapters on the USB-A port, and a sleeping PC on Slave (one
re-enumeration expected).
