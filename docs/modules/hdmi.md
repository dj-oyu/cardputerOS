# hdmi: HDMI output

Paths: `drivers/hdmi/**`, `include/cz/hdmi.h`. The desktop that uses it is in `gui/ui/wm.c`
(see [gui.md](gui.md#hdmi-desktop-window-manager)).

## What it is

The Raspberry Pi firmware owns the HDMI encoder, the PHY, the pixel clock and the EDID: it picks the
mode at boot and `config.txt` can force one. The driver only hands
it pixels and switches the output on and off.

| Path | How | Where |
|---|---|---|
| plane | mailbox `SET_PLANE` (0x00048015), the "firmware KMS" interface of Linux' `vc4_firmware_kms.c`. The HVS reads a buffer in ARM RAM over the bus (0xC0000000 alias) and scales it to `dst_w x dst_h`. Up to `CZ_HDMI_PLANES` (4) layers, plane ids 0..3 of display 2 (HDMI0). An empty `SET_PLANE` hides a plane. RGB565 (VC image type 1), XRGB8888 (44), ARGB8888 (43, premultiplied). The firmware does not set the response bit of this tag, so "no response" counts as success. | real device |
| fb | the classic `ALLOCATE_BUFFER` frame buffer, which QEMU's `bcm2835_fb` shows. One layer, the size of the mode, no scaling. The driver publishes its address in the PV header (`hdmi_fb`, `hdmi_fb_wh`, `hdmi_fb_pitch`, `hdmi_fb_format`, `hdmi_seq`) so `czrun hshot` can take a picture. | QEMU with `czrun --hdmi` |
| none | no HDMI (QEMU without `--hdmi`, the self tests) | |

* **Mode.** Hardware: `GET_DISPLAY_TIMING` / `GET_DISPLAY_CFG`, and the EDID (`GET_EDID_BLOCK_DISPLAY`)
  for the monitor name and size, read once per plug. The firmware on the device answers neither
  timing tag, so the mode comes from the PixelValve 2 registers. They are read only while the firmware
  reports the HDMI power domain (6) on (`GET_DOMAIN_STATE`): with the domain off, or under QEMU in the
  `CZ_FORCE_PLATFORM_HW` build, the access would abort. Otherwise the frame buffer size
  (`GET_PHYS_WH` of display 2) is used. QEMU: the PV header's `hdmi_mode` (czrun
  `--hdmi WxH`, default 1920x1080).
* **Hot-plug.** HPD is GPIO28, active low (Linux `bcm2710-rpi-cm0.dts`). Both edges interrupt; the
  `hdmi` thread debounces (150 ms), powers the output up, re-reads the mode and the EDID and calls the listeners (`cz_hdmi_add_listener`). No polling. In QEMU the PV
  poller watches `hdmi_hpd` (czrun `hdmi plug|unplug`).
* **HPD while blanked.** Many monitors drop HPD for a moment when the signal goes (DELL S2421HGF: 3.7 s after it, run 48).
  After `cz_hdmi_set_power(false)` with a layer shown, changes of HPD are only noted. `cz_hdmi_set_power(true)` brings the
  picture back at once, then the thread looks: same sink, nothing happens; another sink or mode, or none, the listeners are called.
  Within 5 s after that, a loss of HPD counts only if it lasts 1.5 s. Until the output is wanted again an unplugged monitor
  is reported as connected.
* **Booted without a monitor.** The firmware then has no mode and does not pick one later: the monitor gets no
  signal (and may drop and raise HPD for ever). `hdmi_pick_mode` (`hdmi_mode.c`, portable) chooses one from
  the EDID: the preferred mode if it is progressive, at most 1920x1200 and within the firmware's pixel clock limit,
  else another detailed mode, 1080p60, 720p60, 1024x768 or 640x480. `SET_DISPLAY_TIMING` (0x00048017, as in
  `vc4_firmware_kms.c`) sets it. A mode the firmware already has is kept, also for another monitor.
* **Scan-out buffers.** `cz_hdmi_alloc` returns cacheable RAM (64-byte aligned rows) on hardware: draw,
  then `cz_hdmi_flush(px, pitch, y0, y1)` cleans the rows you changed from the data cache. The HVS
  reads the buffer continuously; there is no page flip, so a frame can show a half-drawn region for one
  refresh (the desktop draws small damaged rectangles, so this is not visible in practice).

## Power

* The output is powered (`SET_DISPLAY_POWER`, 0x00048019) only while a sink is connected **and** a
  layer is shown **and** nobody called `cz_hdmi_set_power(false)`. Before powering off, the planes are
  hidden; after powering on they are sent again.
* The firmware leaves HDMI on after boot. If nothing shows a layer within 5 s (`wm.enable=0`, no
  desktop), the `hdmi` thread turns it off.
* Without a monitor at boot the firmware does not start HDMI at all; when one is plugged in, the driver sets the mode.
* The desktop turns the output off with the display: the power manager's sleep (`power.sleep_s`) and
  the root menu's "Turn screen off" blank HDMI as well as the LCD.
* The plane path costs memory bandwidth only for the buffer it scans: a 960x540 RGB565 buffer
  (`wm.lowres=1`) is a quarter of 1920x1080, and the HVS does the upscaling.
* Measured on battery (power.md, HW_BRINGUP run 32): the output at 1080p60 with an idle desktop costs
  about 9–10 mA (40 mW); half resolution about 6 mA; with the output off (`SET_DISPLAY_POWER` 0) the
  current is the same as without a desktop.
* `config.txt` (see the file): `hdmi_group=1` + `hdmi_mode=4` force 1280x720@60, a lower pixel clock;
  `hdmi_force_hotplug=1` for adapters that do not raise HPD.

## API (`include/cz/hdmi.h`)

| Call | |
|---|---|
| `cz_hdmi_info(&i)` | connected, active, on, width, height, refresh, pixel clock, EDID size and name, method, counters |
| `cz_hdmi_connected()` | HPD |
| `cz_hdmi_alloc(w, h, fmt, &pitch)` / `cz_hdmi_free(p)` | scan-out buffer (QEMU: the frame buffer, must be the mode's size) |
| `cz_hdmi_set_layer(n, &layer)` / `(n, NULL)` | show / hide layer `n` (position, size on screen, stacking, alpha) |
| `cz_hdmi_flush(p, pitch, y0, y1)` | after drawing rows `y0..y1` |
| `cz_hdmi_set_power(bool)` | blank / unblank (kept while unplugged) |
| `cz_hdmi_add_listener(fn, arg)` | `fn(bool connected, arg)` from the `hdmi` thread |
| `cz_hdmi_edid(&len)` | the raw EDID |

## Shell

`hdmi` (state), `hdmi probe` (re-read mode and EDID), `hdmi edid` (hex dump),
`hdmi mode` (set the mode from the EDID, hardware only), `hdmi test [W H [16|32]
[DW DH]]` (colour bars in a W x H buffer scaled to DW x DH), `hdmi cursor X Y` (a translucent ARGB layer
on top), `hdmi clear`, `hdmi on|off`, `hdmi power 0|1` (raw `SET_DISPLAY_POWER`), `hdmi regs` (HVS and
PixelValve registers, hardware only, and only while the HDMI power domain is on).

## Tests

* `sh tests/host/hdmi/run.sh`: the choice of the mode (preferred, too fast, DVI, interlaced, no EDID, junk).
* `python3 tests/hwmode/run.py -k build/<hw>/kernel8.img` (a `-D CZ_FORCE_PLATFORM_HW` build): the plane
  path under plain QEMU, where the PixelValve does not exist. The driver must not touch it.

* `python3 tests/integration/run_all.py -B build/<task> --artifacts build/<task>/test-artifacts -k desktop`:
  boots QEMU with `--hdmi`, opens windows, takes `desktop-*.png` from the HDMI frame buffer, unplugs and
  plugs the monitor (see gui.md).
* Real device (2026-12-21, an HDMI capture device as the monitor, 1920x1080@60): the plane path, the
  test pattern (640x360 XRGB8888 scaled to 1920x1080 by the HVS), the ARGB layer on top (premultiplied),
  the desktop at full and at half resolution, `wm off/on`, display sleep turning HDMI off, the 5 s
  power-off after boot with `wm.enable=0`, and `hdmi clear` powering the output down. See
  `docs/HW_BRINGUP.md` (run 28).

## Not tested / limitations

* Swapping monitors with different modes without a restart: the first one's mode is kept.
* Monitors other than the capture device and one 1080p monitor (run 41): other modes, 4:3, 720p, DVI sinks without audio.
* No audio over HDMI, no CEC.
* The `hdmi regs` display-list dump stops at the first word with bit 31 set and does not follow the
  real entry sizes.
* The QEMU path has one layer and no scaling, so `wm.lowres` is ignored there, and a picture over a window (gui.md) is composed by the CPU.
