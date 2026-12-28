# camera: image sensor, CSI-2 receiver, software ISP

Owner: `drivers/camera`. Header: `include/cz/camera.h`. App: `apps/camera` (Camera). Shell: `camera`.

The Cardputer Zero has a Sony **IMX219** on the CM0's CSI-2 receiver: Unicam CSI1, 2 data lanes. Its
control bus is I2C0 (BSC0, GPIO44/45 ALT1). Its enable is `CAM_GPIO` = GPIO40 (active high); the module's
3.3 V comes from an always-on LDO (`CAM_3V3`, schematic V0.6.1). The **Cardputer Zero Lite has no camera**.
Everything works without one:

* `cz_camera_present()` is false and `cz_camera_open()` returns `-CZ_ENODEV`;
* the `camera` command prints "no camera on this device" and exits with status 1;
* the launcher hides Camera, and `app camera` shows a notice.

## Files

| File | What |
|---|---|
| `camera.c` | Core: open/close, frame conversion, AE/AWB loops, capture, BMP writer, photo names, suspend on display sleep, shell command `camera` |
| `isp.c`, `isp.h` | Portable software ISP (host tested): box or bilinear demosaic, black level, white balance, sRGB gamma, RGB565 or grey, statistics, AE and AWB |
| `imx219.c` | Hardware backend: power, probe, sensor registers (from the Linux imx219 driver), exposure and gain |
| `unicam.c`, `unicam.h` | Hardware: the Unicam CSI-2 receiver: clock, power domain, IRQ 39, 4 buffers, shadow address registers |
| `pv_camera.c` | Emulator backend: `struct czpv_camera` (`CZPV_F_CAMERA`), frames in the PV window |
| `cam_priv.h` | Backend interface (`cam_backend_t`) |

## API

```c
bool cz_camera_present(void);
void cz_camera_info(cz_camera_info_t *out);
int  cz_camera_open(const cz_camera_config_t *cfg);    /* NULL = 320x240 RGB565 15 fps */
int  cz_camera_frame(cz_camera_frame_t *out, int timeout_ms);
int  cz_camera_capture(u16 w, u16 h, u8 format, cz_camera_frame_t *out, int timeout_ms);
void cz_camera_close(void);
int  cz_camera_save_bmp(const char *path, const cz_camera_frame_t *f);
int  cz_camera_photo_path(char *out, size_t len);      /* /sd/DCIM/IMG_0001.bmp, ... */
```

One user at a time.

* **Output sizes.** The raw size (bilinear demosaic) or raw/2, raw/4, raw/8 (box average of Bayer quads).
  * On hardware: 1280x960, 640x480, 320x240, 160x120.
  * In the emulator: 640x480 down to 80x60.
* **Two buffers.** `cz_camera_frame()` returns the preview buffer. `cz_camera_capture()` converts the next
  frame into a second buffer at another size, so a photo does not stop the preview.

## Sensor mode (hardware)

* **Readout.** A 2560x1920 centre crop at (360, 272), with 2×2 analog binning, gives 1280x960 RAW8 (CSI-2
  data type 0x2A, RGGB).
* **Clock.** The module has its own oscillator, which is 20 MHz on the Cardputer Zero, not the usual
  24 MHz. This was measured in run 25: the sensor's frame counter ran at 5/6 of the planned rate.
  `camera.clock_khz` (default 20000) sets it.
  * The line time is 3448 pixel clocks. The pixel clock is the module's clock × 57 / 3 × 2 / 5, so a
    line takes 22.684 µs at 20 MHz.
  * `EXCK_FREQ` (0x012a) stays at 24 MHz on purpose. The PLL pre-divider registers hold 3, which means
    "auto": the sensor picks the divider from `EXCK_FREQ`. At 24 it divides by 3. At 20 it divides by 2,
    and the PLL runs 1.5× faster than the Linux driver's operating point (measured: 1.5× the frame
    rate).
* **Frame rate.** VTS = 1e9 / (fps × line time in ns) lines, at least 496. The default is 15 fps, the
  maximum 30.
* **Exposure and gain.** The exposure is in lines, at most VTS − 4. Analog gain code = 256 − 65536 / gain,
  up to 10.7×. The rest goes to digital gain, up to 16× in total.
* **Black level** 16. `camera.test_pattern=2` makes the sensor send colour bars.

## ISP and control loops

The conversion is split into 16 bands of rows, shared with the worker cores (`cz_parallel_for`; `isp_begin` / `isp_rows`,
same pixels and statistics as in one go: host test). On the device at 1 GHz: 640x480 in 8.4 ms instead of 33.3 ms, 320x240 in 3.2 ms
instead of 12.8 ms. `camera` shows the time of the last one.

Per frame, in this order:

1. **Black level.**
2. **Demosaic**: box average, or bilinear at full size.
3. **White balance**: gains on red and blue.
4. **sRGB gamma.**
5. **Output**: RGB565 or 8-bit grey.

**Statistics** are gathered on the way, in the linear domain. They feed two control loops:

* **Auto exposure.** The linear mean green is driven towards `camera.ae_target` (default 46, the result of
  18 % grey after gamma).
  * Damped, with a ±7 % dead band.
  * Exposure first; gain only when the frame time is the limit.
  * More than 3 % clipped pixels pulls it down.
  * New settings are skipped for 2 frames while the sensor applies them.
* **Auto white balance.** Grey world over the *near-neutral* pixels: red and blue within ±20 % of green after
  the current gains.
  * Rate 0.3 when at least 1 % of the frame is near-neutral.
  * Otherwise plain grey world at rate 0.05.
  * Gains are limited to 0.5–4.
  * Each sensor starts from a daylight prior (IMX219 1.60/1.50).

### AWB limit

Grey world cannot tell a beige wall in daylight from a grey card under warm light. If the current gains are
far off (more than ~40 % from the truth), the near-neutral set can lock onto such a surface. The host test
maps the basin.

`camera.wb=R,B` (e.g. `1.8,1.4`) sets fixed gains and turns AWB off. `camera.awb=0` keeps the current gains.

## Power

* **Off when closed.** The sensor (GPIO40), the I2C0 pins, the CSI1 power domain and the CAM1 clock are on
  only between open and close. The boot probe powers the sensor for about 20 ms; `camera.probe=0` skips it.
* **Off for at least 10 ms.** GPIO40 switches the module's supplies and XCLR together. Powered up again
  0.7–1.0 ms after a power-off, the sensor does not answer on I2C ("imx219 not answering") until the next
  power cycle. Shorter (up to 0.6 ms) and longer (1.1–50 ms) off times were fine (HW_BRINGUP run 27). The
  backend waits out the rest of 10 ms before it powers up again, so a close followed at once by an open
  takes about 9 ms longer.
* **Display sleep.** A PM listener suspends an open camera when the display goes to sleep, and the next frame
  resumes it. The Camera app closes the camera when the display sleeps and while the photo viewer is open.
* **Frame waits.** The core waits for frames on a wait queue, woken by the Unicam IRQ or the PV poller. It
  never polls.

## Emulator

`tools/emu/czsensors.py` (czrun) and `emu/core/sensors.c` (the GUI bridge) render one 640x480 RAW8 RGGB
test scene: sky, sun, house, hills and a colour chart.

* The colour response is red 0.55, green 1, blue 0.7. A good white balance is therefore r 1.82, b 1.43.
* Each frame scales the scene by exposure × gain / 10 ms × light, plus black level 16.
* czrun script verb: `camera light L` (1 = daylight).
* `czrun --lite` leaves the device out.

## Tests

* `sh tests/host/camera/run.sh`:
  * output sizes and argument checks;
  * flat fields in every Bayer order, mode and size;
  * black level, gains and clipping;
  * flips;
  * AWB convergence from realistic starts, and the lock-in limit;
  * AE at four light levels and with clipped highlights.
* `run_all.py -k camera`:
  * `camera_stream`: frame rate, AE, AWB, a 640x480 BMP;
  * `camera_app`: viewfinder, dark scene, G + Tab (grid and half size), V held with no photos (the camera
    keeps running), a photo at the full size again, V held again (the viewer opens once: the key repeat
    must not toggle it back) (`camera-*.png`).
* `tests/hwmode/run.py ... camera "camera snap"`: the hardware path fails cleanly without a sensor.

Shell options: `camera snap [FILE] [WxH] [gray] [Nfps]`, `camera stream [N] [WxH] [gray] [Nfps]` (1–30 fps,
default 15).

## On hardware (run 25 in docs/HW_BRINGUP.md)

**Verified** with the sensor's colour-bar test pattern (`camera.test_pattern=2`): the bars arrive in the
right order and colours. That covers:

* the probe (10.6 ms at boot) and the power-up;
* the register table, the 2-lane CSI-2 link and the Unicam buffers and IRQ (0 errors, 0 dropped);
* the RGGB order, the ISP and the BMP writer;
* the frame rate after the clock fix: 30.0, 15.0, 9.8 and 5.0 fps for 30, 15, 10 and 5 asked;
* stopping the sensor when the display sleeps, and starting it again for a shell stream;
* closing and opening again at once: 0 failures in 90 tries with off times of 0–20 ms after the 10 ms
  minimum was added (before it, every try at 0.7–1.0 ms failed);
* a live indoor scene, held by hand: upright and not mirrored. Auto exposure settled at 66.6 ms (the
  maximum) and 5.58× gain, brightness 99; white balance r 1.40, b 1.86.

**Open:**

* **Other light.** Auto exposure and white balance outdoors and under other lamps.
* **A hang.** Once, a debug build stopped answering (USB, and the boot log's 30 s save) during the first
  `camera stream` right after its commit. It did not happen again in 16 later streams, with or without the
  debug code; see run 25. It is probably the I2C interrupt storm fixed in run 26 (soc.md), which froze the
  Camera app the same way. That is not confirmed.

`camera stream 60 160x120 30fps` measures the frame rate. The V0.3 boards powered the camera from GPIO16
(vendor overlay `camera-gpio16-high`). On V0.6.1, GPIO16 is the IO expander's reset, so this driver never
touches it.
