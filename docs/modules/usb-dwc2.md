# usb-dwc2: DWC_otg USB device controller (real hardware)

Owner paths: `drivers/usb/**`, `tests/host/usb_dwc2/**`, this file.

On the Cardputer Zero (CM0 = BCM2837/RP3A0), the right-hand USB-C port is routed to the SoC's
Synopsys DWC_otg 2.80a core when the Host/Slave switch is in **Slave** position. The core sits at
bus 0x7E980000 (`CZ_PERIPH_BASE + 0x980000`), uses IRQ `CZ_IRQ_USB` (9) and has an internal
UTMI+ high-speed PHY. This module drives the core in **device mode** and registers it as the
`"dwc2"` UDC of `include/cz/usb_udc.h`. services/usb (gadget core and mass storage) is its only
user. In the emulator, drivers/pv's paravirtual UDC registers instead. With the switch on **Host**
the same core runs in host mode for the board's USB hub: see [usb-host.md](usb-host.md)
(`drivers/usb/dwc2_host.c`, which also decides who owns the core).

## Files
| File | What |
|---|---|
| `drivers/usb/dwc2.c` | The driver: bring-up, FIFO RAM layout, IRQ + worker thread, ep0 state machine, bulk/interrupt PIO transfers, halt/dequeue, bus events, `cz_udc_driver_t` ops, initcall |
| `drivers/usb/dwc2_cmd.c` | `dwc2` shell command and a minimal built-in test gadget (vendor class, bulk source/sink) |
| `drivers/usb/dwc2_regs.h` | Register map (databook names: offsets, bits) |
| `drivers/usb/dwc2_priv.h` | `dwc2_rd/dwc2_wr` (MMIO, or the register model under `-DCZ_DWC2_HOST_TEST`), layout/status types, test hooks |
| `tests/host/usb_dwc2/model.c,h` | Register-level DWC2 device-mode model and simulated USB host (with protocol-rule checking) |
| `tests/host/usb_dwc2/test_dwc2.c` | Mocks (time, threads, semaphores, IRQ, mailbox), fake gadget that checks the UDC contract, scenarios |
| `tests/host/usb_dwc2/run.sh` | Builds and runs the host tests (ASan + UBSan). Pass `-v` for the driver log and shell output |

## Registration and power
- `dwc2_init` runs at `CZ_INIT_DRIVER`. It registers `"dwc2"` with `cz_udc_register_driver()` on
  every platform except `CZ_PLATFORM_EMU`, where pv_udc is used.
  - The reference is **weak**: without services/usb in the build, the driver simply stays
    unregistered.
  - Registration doesn't touch the hardware. services/power switches the USB power domain off at
    boot.
- `start()` powers the domain on: `cz_mbox_set_power_state(CZ_PWR_USB, on, wait)`.
- `stop()` soft-disconnects, completes all requests, releases the IRQ and powers the domain off.

## Bring-up sequence (`start`)
Every wait is bounded. Failures return `-CZ_ENODEV` or `-CZ_ETIMEDOUT`, quiesce the core and
power it off again. `dwc2` shows the step that failed.

| Step | What |
|---|---|
| power | Mailbox power on. Fails with `-CZ_ENODEV` |
| id | GSNPSID must be `0x4F54xxxx`. Checks GHWCFG2/3/4: dynamic FIFO, **dedicated TX FIFOs**, UTMI+ HS PHY, ≥ 256 FIFO words. Plain QEMU fails here: its 2.94a model reports no dedicated FIFOs |
| reset | Wait for AHBIdle (100 ms), CSftRst, wait for it to self-clear (50 ms), wait for AHBIdle |
| phy | UTMI+ (ULPI_UTMI_Sel = 0, PHYSel = 0), PHYIf16 per GHWCFG4 (8 bit on BCM). Another soft reset if these bits changed. TOutCal 7, USBTrdTim 9 (8 bit) / 5 (16 bit), no HNP/SRP, ForceDevMode |
| device mode | Wait 25 ms (databook), then poll GINTSTS.CurMod for ≤ 100 ms. A host-only core fails with `-CZ_ENODEV` |
| fifo | Per-FIFO maxima = power-on depths (read once, then cached). Layout below. GDFIFOCFG, flush all |
| device | DCTL.SftDiscon=1 (set as soon as device mode is up), DCFG = HS (or FS) + address 0, clear all EPs, masks, arm ep0 for SETUP. Then IRQ, GAHBCFG, SftDiscon=0 (D+ pull-up) |

**FIFO RAM** (4080 words on BCM, in words):

| FIFO | Target | On BCM (caps: RX 4096, EP0 256, TXn 512) |
|---|---|---|
| RX | 2048 | 2048 (15 HS packets of OUT buffering) |
| EP0 TX | 64 | 64 |
| TX1 | 1024 | **512**: capped, 4 HS packets (bulk IN) |
| TX2..7 | 128 each | 128 |
| End | | 3392 of 4080 |

If the RAM is too small, the layout shrinks RX (down to 512), then TX1, then drops FIFOs from the
top. `dwc2_fifo_layout()` is unit tested.

IN endpoint *n* gets TX FIFO *n* when it is big enough, otherwise the largest free one (bulk) or
the smallest adequate one (interrupt). With FIFO *n* on endpoint *n*, "DTXFSTSn" means the same
register whichever way the core indexes it.

## PIO, not DMA (and why)
The core runs in **Slave (PIO) mode**:
- SETUP and OUT data are popped from the shared RX FIFO (GRXSTSP, then data words).
- IN data is written to the endpoint's dedicated TX FIFO.

Reasons:
- **Correctness first.** No cache maintenance and no bounce buffers. Requests may use any
  alignment, as the contract allows, and the driver uses word or `memcpy` paths.
  - Internal DMA would need bus addresses through the 0xC0000000 alias.
  - It would also need clean/invalidate around every transfer, plus the BCM "wait for AXI writes"
    AHB setting.
  - And its descriptor or buffer-DMA state machine has more failure modes nobody can debug
    without a board.
- **Throughput is enough.** The host test counts **≈ 130 MMIO accesses per 512-byte HS packet**
  (128 FIFO words + ~2 control), for both IN and OUT.
  - At an assumed 80–200 ns per uncached peripheral access, that is 10–26 µs per packet, or
    20–50 MB/s of raw copy bandwidth.
  - IN refills when TX FIFO 1 is completely empty (4 packets). Each cycle is about 50 µs of
    refill, about 15 µs of IRQ and worker latency, and about 50 µs to drain 2 KiB at the bus rate.
  - Expected bulk IN is roughly **15–19 MB/s**. OUT is similar, with 15 packets buffered in the
    RX FIFO.
  - This is well above the 5 MB/s target and above what the SD card sustains for writes. Measure
    it on the board (checklist below).
- The model test also bounds interrupts: **50 IRQs for a 196-packet (100 000 B) IN transfer**
  and 10 IRQs for 64 KiB OUT. There are no SOF interrupts and no polling.

TxFEmp is a level status bit. It is unmasked (DIEPEMPMSK) only while the current chunk still has
data to load, so it can't storm. GAHBCFG.NPTxFEmpLvl = 1 means "completely empty".

## Threading
- **IRQ handler**: `irqs++`, clear GAHBCFG.GlblIntrMsk (drops the interrupt line), post the
  worker semaphore.
- **Worker thread "usb-dwc2"** (32 KiB stack, `CZ_PRIO_HIGH`, created at the first start and then
  reused):
  - drains GINTSTS: reset, enum done, OTG/session, RX FIFO in batches of 32 entries, endpoint
    interrupts, suspend/resume;
  - dispatches SETUPs;
  - runs completions;
  - sets GlblIntrMsk again.
  - It yields every 2 ms during long bursts and ends a round after 4096 passes, so a stuck status
    bit can't spin it.
- **Completions** always go through a done list that only the worker's top level flushes. So no
  completion runs nested in a `cz_udc_*` call made by the gadget, as the contract requires.
  - Dequeue, disable and halt complete asynchronously: the worker is kicked.
  - Before the gadget's `reset()` / `disconnect()`, all `-CZ_ESHUTDOWN` completions are delivered.
  - Before a new `setup()`, an aborted ep0 request has already completed with `-CZ_EIO`.
- **`stop()` from another thread**: posts a stop request and waits ≤ 3 s for the worker to finish
  it. The worker soft-disconnects, completes everything with `-CZ_ESHUTDOWN` and calls
  `disconnect()`.
- **`stop()` from a gadget callback** (worker thread): runs inline. Its completions are then
  nested in that `stop()` call. Avoid this; services/usb stops from its own thread.
- While stopped or waiting for a host, the driver takes no interrupts and does no polling (tested:
  0 IRQs and 0 worker steps over 60 s).

## Device-mode behaviour
| Event | What the driver does |
|---|---|
| USBRst | Every non-zero EP is stopped with the databook procedures, its requests complete with `-CZ_ESHUTDOWN` and it is deactivated. ep0 aborted, OUT EPs NAKed, all TX FIFOs flushed, DCFG.DevAddr = 0, ep0 armed |
| EnumDone | DSTS speed: 0 = HS, 1/3 = FS, 2 = LS. ep0 MPS 64. Then `ops->reset(speed)` |
| ep0 | Always armed for SETUP: SUPCnt 3 with one 64-byte window, so it works whether or not the core clears EPEna after a SETUP. Back-to-back SETUPs: the last one wins. SET_ADDRESS is handled inside the driver: DCFG.DevAddr is written before the status ZLP and the core switches after the status stage. IN data is ≤ 64 B per programming, clipped to wLength, with a ZLP when it is shorter than wLength and a multiple of 64. The OUT data stage is armed per packet and completes on a short packet or wLength (overflow gives `-CZ_EIO` + STALL). Gadget reject, or no request queued for a data stage, gives STALL on both directions (the next SETUP clears it). A SETUP during a data stage aborts it |
| Bulk / interrupt | MPS 512 HS / 64 FS. Chunks ≤ min(64 KiB, 65535 B, 511 packets) rounded to MPS. IN adds a ZLP when `req->zero` and the length is a non-zero multiple of MPS. OUT programs whole packets, ends on a short packet, the buffer full (continuing across chunks) or a ZLP. Excess data is dropped and gives `-CZ_EIO` |
| Halt | IN: STALL+SNAK (an active transfer is stopped and resumes from what the host acknowledged). OUT: STALL. Clear: STALL off + SETD0PID (toggle reset), and queued requests restart. Allowed with requests queued: BOT queues the CSW on a halted bulk-IN |
| Dequeue | Active IN: SNAK, wait for INEPNakEff, EPDis, wait for EPDisbld, flush its FIFO. Active OUT: DCTL.SGOUTNAK, drain the RX FIFO up to the GOUTNakEff entry, EPDis, wait, CGOUTNAK. Status `-CZ_ECANCELED` with `actual` = what was transferred |
| Suspend / resume | USBSusp with DSTS.SuspSts gives `suspend()`, unless B-session is invalid (see VBUS). WkUpInt gives `resume()` |
| Disconnect | GOTGINT.SesEndDet (VBUS gone), or suspend without B-session valid. Same cleanup as reset, then `disconnect()`. GINTSTS.SessReqInt (VBUS back) is counted in `sessions` |

### VBUS sensing
- **Sensing works** (VBUS of the USB-C port reaches the SoC's VBUS input): unplugging gives
  `SesEndDet` and GOTGCTL.BSesVld = 0, which the driver reports as `disconnect()`.
- **VBUS tied to 5 V on the module side** (as on the Pi Zero's OTG port): BSesVld is always 1, so
  an unplug looks like a **USB suspend**. Circle treats every suspend as an unplug; Linux's bcm2835
  parameters use no B-valid override.
  - The driver reports `suspend()`. A later bus reset still triggers the usual `reset()` cleanup.
- **Neither case known yet**: deciding that a long suspend means "unplugged" is policy, and belongs
  to services/usb. See `docs/requests/usb-dwc2.md`.
- **B-valid override**: `dwc2 bvalid on` sets GOTGCTL.BValidOvEn/BValidOvVal (bits 6/7) for the
  opposite case, where the input is unconnected so B-session is never valid. On 2.80a these bits
  may be reserved: `dwc2` shows whether B-session reads valid.

## Shell: `dwc2`
| Command | What |
|---|---|
| `dwc2` | State (started/connected/configured/suspended, speed, address, B-session), last start failure + step, IDs, FIFO layout, counters (irqs, worker rounds, resets, setups, stalls, suspends, disconnects, sessions, errors, timeouts, rx dropped, ep0 aborts, bytes) |
| `dwc2 regs` | Global/device register dump, DIEPTXFn, EP0–3 control/int/size/FIFO status, ep0 state (started only) |
| `dwc2 probe` | Power on, print GSNPSID / GHWCFG2-4 decoded, power off |
| `dwc2 start [fs]` | Built-in **test gadget**: 1209:0001, vendor class, bulk 0x81 = endless source, 0x01 = sink, 2×16 KiB requests each. `fs` = full speed only |
| `dwc2 stop` | Stop the test gadget (prints bytes sourced/sunk) |
| `dwc2 bvalid on\|off` | B-valid override (applies now and at the next start) |

The test gadget and services/usb exclude each other: whichever starts first owns the controller,
and the other gets `-CZ_EBUSY`.

## Tests
`tests/host/usb_dwc2/run.sh`: **1437 checks, 0 failures**, ASan + UBSan, about 126 000 modelled
register accesses.
- **The model**, written from the databook semantics:
  - CSftRst self-clears and resets the CSRs and FIFOs. Forced device mode takes effect after
    20 ms.
  - W1C GINTSTS/GOTGINT and level bits.
  - GRXSTSP queue with SETUP data / SETUP done (pushed on the next ep0 token) / OUT data / OUT done
    / global-OUT-NAK entries.
  - DIEPTSIZ/DOEPTSIZ counters: XferSize per load, PktCnt per packet sent.
  - Per-FIFO TX loading with packet boundaries, DTXFSTS, TxFEmp level, DIEPEMPMSK, DAINT/DAINTMSK
    gating, SNAK→INEPNakEff, EPDis rules.
  - Address grace until the SET_ADDRESS status stage, data toggles, power-on FIFO depth caps.
- **Violations it reports**: unpowered access, EPDis before NAK effective, TSIZ written while
  enabled, flush of an active FIFO, FIFO over/underflow, unread RX data, stale TX data, SETUP with
  ep0 OUT disarmed, SOF unmasked, PHY change without reset, overlapping FIFOs, DMA enable, toggle
  errors.
- **Scenarios**:
  - FIFO layout (BCM, uncapped, small, impossible, invariants for 160 sizes).
  - Initcall per platform.
  - Start failures: no power domain, wrong ID, reset hang, host-only QEMU core (≤ 200 ms, core
    quiet, powered off, no IRQ).
  - Register programming.
  - Idle: 0 IRQs in 60 s.
  - Enumeration:
    - GET_DESCRIPTOR: 18 B, clipped, 200 B multi-packet, 64 B + ZLP, exact wLength, empty.
    - SET_ADDRESS (never reaches the gadget), SET_CONFIGURATION.
    - Stalls: unknown request, missing data-stage request, OUT overflow.
    - OUT data stage, double ep0 queue, back-to-back SETUPs, SETUP aborting an IN data stage.
  - Bulk OUT: 31-byte CBW, 64 KiB (2 chunks, RX FIFO full / NAK), spanning 2 requests, 700 B
    exact and overflow, ZLP.
  - Bulk IN: 1024 + ZLP, 1000 short, 512 without ZLP, 100 000 B, 0-byte request, 2×600.
  - Halt/clear-halt (toggle reset, halt mid-transfer resumes, OUT, unknown EP).
  - Dequeue (active IN/OUT, waiting, finished).
  - Reset during IN+OUT transfers (completions before `reset()`, also with reset+enum in one IRQ).
  - Suspend/resume, session end, VBUS loss during suspend, B-valid override.
  - Stop with pending requests (no register access afterwards), then restart.
  - Full speed.
  - The `dwc2` shell incl. the test gadget being enumerated and streaming, and the QEMU failure
    output.
- **Mutation check**: 18 deliberately broken driver variants (missing toggle reset, missing flush,
  no ZLP, address not cleared, EPDis without NAK, no global OUT NAK, inline completions, SOF
  unmasked, no PHY reset, interrupt not re-armed, …) are all caught.

**Plain QEMU, hardware mode** (`tests/hwmode/run.py … dwc2 "dwc2 probe" "dwc2 start" "dwc2 stop"
uptime`):
- `dwc2 probe` reports QEMU's 4f54294a host-only core.
- `dwc2 start` fails cleanly at step `id` with -19, with no IRQ and the power domain off again.
- Result: `[hwmode] PASS`.

## Host/Slave switch and host mode
The core is shared with the host controller driver in `dwc2_host.c`; its role manager hands it over
([usb-host.md](usb-host.md)). The device driver uses weak references, so a build without host
mode behaves as before:
- `start()` first asks `dwc2_role_take(DEVICE)`. While host mode runs it returns `-CZ_EBUSY` and
  the core is not touched (log: "the controller is in host mode").
- Bring-up step `switch` (before device mode is forced): `dwc2_switch_probe()` (dwc2_host.c) puts
  the core in host mode for up to 300 ms and looks for the board's hub on the port. The ID pin
  (`GOTGCTL.ConIDSts`) is not usable on the Cardputer Zero (it reads low on Slave 50 ms after
  power-up, high on Host), so it is only logged. Hub found = the switch is on Host and the port is
  wired to the hub, not to a PC: the core is powered off, `start()` returns `-CZ_EBUSY` and
  `dwc2_role_id_event(true)` lets the role manager start host mode. The probe adds about 0.55 s
  to every start.
- While running: a suspend or a disconnect after a connection (the PC went away: a flip to Host
  looks like this) calls `dwc2_role_host_lost()`. The role manager waits 1 s and, if the device
  side is still idle, looks for the hub. ConIDStsChng is only logged.
- `stop()` gives the role back.
`tests/host/usb_dwc2` covers these paths (`t_role`, with a stub switch probe).

## Limitations
- No isochronous endpoints (the contract has none), no remote wakeup, no LPM, no test modes. EP0
  MPS is 64.
- PIO only. If measurements on the board fall short, buffer DMA is the next step: bus addresses
  via the 0xC0000000 alias, clean/invalidate per transfer, GAHBCFG with the BCM AXI-wait bit.
- Unplug detection without VBUS sensing depends on services/usb policy (see above).
- `stop()` called from a gadget callback runs its completions nested in that call.

## Hardware bring-up checklist
Order matters: each step assumes the previous one worked. Commands are typed on the device shell.
1. **Controller alive**: `dwc2 probe` should show `GSNPSID 4f54280a`, int-DMA arch, 8 device EPs,
   7 TX FIFOs (dedicated) and 4080 FIFO words. Anything else (e.g. `00000000`) means the power
   domain or the address is wrong; check `power` and `dmesg`.
2. **Start without a cable**: run `dwc2 start`, then `dwc2`. It should say `started`, list the
   FIFO words `rx 2048, ep0 tx 64, tx1 512`, and show `irqs 0`.
   - If start failed, the printed step tells where: `reset` = core never left soft reset,
     `device mode` = ForceDevMode ignored.
   - Note the **B-session** value: `not valid` without a cable means VBUS sensing works.
   - `dwc2 regs`: DCTL bit 1 (SftDiscon) must be 0, GINTMSK should be `c00c3814`, GUSBCFG should
     have bit 30 set.
3. **Plug into the PC** (switch on **Slave**): `dwc2` should report `connected`, speed `high`,
   `resets 1`, `setups` > 0, address ≠ 0, then `configured` after the PC loads the device.
   - On a PC: `lsusb` / `system_profiler SPUSBDataType` shows 1209:0001 "dwc2 test gadget".
   - With `resets 0` but `sessions 1`, the pull-up is not seen: check DCTL, the cable and the
     switch position.
   - With `resets` > 0 and `setups 0`, check the RX FIFO (`dwc2 regs`: GRXFSIZ, GINTSTS bit 4).
   - `dwc2 start fs` checks the full-speed path if high speed fails (bad cable or PHY).
4. **Throughput**, from the PC with pyusb (vendor class; on Linux you need root or a udev rule):
   ```
   python3 -c "import usb.core,time;d=usb.core.find(idVendor=0x1209,idProduct=0x0001);d.set_configuration();t=time.time();n=sum(len(d.read(0x81,16384,2000)) for _ in range(640));print(n/(time.time()-t)/1e6,'MB/s IN')"
   python3 -c "import usb.core,time;d=usb.core.find(idVendor=0x1209,idProduct=0x0001);d.set_configuration();b=bytes(16384);t=time.time();[d.write(0x01,b,2000) for _ in range(640)];print(640*16384/(time.time()-t)/1e6,'MB/s OUT')"
   ```
   Then run `dwc2`: `errors 0`, `timeouts 0`, `rx dropped 0`, and bytes in/out match. The target
   is ≥ 5 MB/s; ~15 MB/s is expected.
5. **Unplug**: `dwc2` should show `disconnects 1` (VBUS sensing works) or `suspended` (VBUS tied
   high, so services/usb must apply its suspend policy). Plug in again: `resets` increments and
   the device re-enumerates.
   - If B-session never reads valid, try `dwc2 bvalid on`, then `dwc2 stop` and `dwc2 start`.
6. **Stop**: `dwc2 stop` prints the bytes, and the PC sees a detach. `power` shows the USB domain
   off.
7. **Mass storage**: run `dwc2 stop`, then start the real gadget with `usb drive` (or
   `usbmsc start`).
   `dwc2` then shows the same counters. Copy a large file to the drive and check `errors` stays 0.
