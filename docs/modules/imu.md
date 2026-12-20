# imu: motion sensor (accelerometer, gyroscope, magnetometer)

Owner: `drivers/imu`. Header: `include/cz/imu.h`. App: `apps/level` (Level). Shell: `imu`.

The Cardputer Zero has a Bosch **BMI270** (accelerometer + gyroscope) on I2C1 at 0x68. Boards from V0.5 on
also have a Bosch **BMM150** magnetometer behind the BMI270's auxiliary I2C master. The **Cardputer Zero
Lite has no IMU**. Everything works without one:

* `cz_imu_present()` is false;
* every other call returns `-CZ_ENODEV`;
* the `imu` command prints "no IMU on this device" and exits with status 1;
* the launcher hides Level;
* `app level` shows a notice.

## Files

| File | What |
|---|---|
| `imu.c` | Core: backend registry, open/close reference count, suspend on display sleep, magnetometer offset (`imu.mag_offset`), shell command `imu` |
| `imu_math.c` | Portable (host tested): axis mapping, BMI270 unit conversion, BMM150 trim parsing and compensation, `cz_imu_tilt()`, `cz_imu_heading()` |
| `bmi270.c` | Hardware backend (`CZ_PLATFORM_HW`): probe, configuration upload, aux magnetometer, read, power down |
| `pv_imu.c` | Emulator backend: `struct czpv_imu` (`CZPV_F_IMU`), read with a sequence-counter check |
| `imu_priv.h` | Private declarations shared by the files above |
| `LICENSE.bosch` | BSD-3-Clause notice for the BMM150 compensation formulas (from Bosch's BMM150 SensorAPI) |

## API

```c
bool cz_imu_present(void);
void cz_imu_info(cz_imu_info_t *out);       /* name, ranges, users, suspended, mag offset, counters */
int  cz_imu_open(void);                     /* reference counted; powers the sensors up */
int  cz_imu_read(cz_imu_sample_t *out);     /* newest sample, device axes, g / deg/s / uT / C */
void cz_imu_close(void);                    /* last close: everything suspended again */
void cz_imu_set_mag_offset(const float off_ut[3], bool save);
void  cz_imu_tilt(const cz_imu_sample_t *s, float *pitch_deg, float *roll_deg);
float cz_imu_heading(const cz_imu_sample_t *s);   /* 0..360 clockwise from magnetic north, -1 = none */
```

Device axes: x to the right (towards Enter), y to the top edge of the screen, z out of the keyboard. A device
lying flat reads a = (0, 0, +1 g). Pitch is positive when the top edge goes up. Roll is positive when the
right side goes down. The heading is tilt compensated: E = M × U and N = U × E, with U = the accelerometer
reading ("up").

## Power

* **No timers and no polling.** INT1/INT2 are not wired, so `cz_imu_read()` fetches the newest sample over
  I2C (about 0.3 ms) and nothing runs between reads. The Level app reads at 20 Hz while it is in front.
* **Suspend.** Before the first open and after the last close the BMI270 is in advanced power save (a few
  µA). The magnetometer is in suspend.
* **Display sleep.** A PM listener suspends an open IMU when the display goes to sleep. The next
  `cz_imu_read()` powers it up again (a few ms), so a reader that keeps running still works.

## Hardware backend (BMI270)

1. **Boot** (`CZ_INIT_DRIVER`): one CHIP_ID read (0x24). No answer logs "no IMU at 0x68 (no answer): a
   Cardputer Zero Lite?".
2. **First open**: the 8 KiB configuration image ("feature engine") is uploaded in 64-byte bursts.
   * The file is set by `imu.config`, default `/sd/firmware/bosch/bmi270-config.bin`.
   * `tools/fetch_firmware.py` extracts it from Bosch's BMI270_SensorAPI and `tools/mkimage.py` puts it on
     the card.
   * If the chip still holds it after a warm reboot, the upload is skipped.
   * A missing file returns `-CZ_ENOENT`; the Level app says which file is missing.
3. **Magnetometer**: the BMM150 is detected on the first open through the aux interface (chip ID 0x32 at
   0x10). Then its trim registers are read and the BMI270 polls it at 25 Hz by itself ("data mode").
4. **Open**: accel 100 Hz ±8 g, gyro 100 Hz ±2000 °/s, temperature.
5. **Axis mapping**: `imu.axes` and `imu.mag_axes` (e.g. `-y,x,z`) map chip axes to device axes (x right,
   y towards the top edge, z out of the screen). The defaults, `y,-x,z` for the BMI270 and `y,x,-z` for the
   BMM150, were measured on a V0.6 board (see "On hardware" below).

## Magnetometer calibration

Hard-iron offset (the board's own field) in µT, subtracted from every reading:

* the Level app's compass: Enter, then turn the device through every orientation for up to 20 s;
* `imu.mag_offset=x,y,z` in `settings.ini`;
* `cz_imu_set_mag_offset()`.

The Level app fits a sphere to the readings by least squares (`cz_imu_cal_reset/add/solve` in
`imu_math.c`): its centre is the offset. Unlike the midpoint of the minima and maxima, the fit does not
need every axis turned to both ends. A fit with a field below 15 µT or above 100 µT is rejected.

Calibrate away from magnets and steel. A laptop, a phone or a steel desk a few centimetres away adds a
field as strong as the earth's, and the heading can then be off by tens of degrees. On the device a
spot like that read 75 to 80 µT after calibration, where the earth's field is about 46 µT.

There is no soft-iron correction.

## Emulator

`tools/emu/czsensors.py` (czrun) and `emu/core/sensors.c` (the emulator GUI bridge) simulate the sensor:

* the device's orientation gives the accelerometer reading;
* the field is 30 µT north and 35 µT down;
* the temperature is 25 °C.

czrun script verbs:

* `imu tilt PITCH ROLL [HEADING]`;
* `imu accel X Y Z`;
* `imu gyro X Y Z`;
* `imu nomag`.

`czrun --lite` (or `CZ_MODEL=lite`) leaves the device out, as on a Lite. See [emu.md](emu.md).

## Tests

* `sh tests/host/imu/run.sh`: axis parsing, unit conversions, BMM150 compensation against a double precision
  reference of Bosch's formulas, tilt and heading over a 17×17×24 grid of orientations, and the
  calibration fit (a full sphere, a 60° cap, a noisy hemisphere; too few, repeated and coplanar points
  are refused).
* `run_all.py -k imu`:
  * `imu_read`: the shell command follows the simulated orientation;
  * `level_app`: the bubble and the compass move, and Enter calibrates the compass while the simulated
    device turns (screenshots `level-*.png`);
  * `lite`: no IMU and no camera, with the notices and exit status 1.
* `tests/hwmode/run.py ... imu "imu read"`: the hardware path fails cleanly without the chip.

## On hardware (run 25 in docs/HW_BRINGUP.md)

**Verified** on a V0.6 board:

* the probe (418 µs);
* the configuration upload (843 ms on the first open);
* the BMM150 detection and its data mode;
* lying flat: accel (0.02, 0.02, 0.99) g, gyro below 0.3 °/s, 33 °C;
* the accelerometer axes: standing on the keyboard edge, standing on the left edge and lying flat;
* the BMM150 axes, relative to the BMI270: from a sphere fit of a hand-turned recording, the rotation that
  keeps the angle between gravity and the field constant;
* the board's own field: about 38 µT;
* the compass, lying flat after a calibration away from magnets: turning 90° at a time read 15, 91, 187,
  278°, and a phone in the same place read 10° where the device read 7 to 9°.

**Open:**

* the heading while tilted (the tilt compensation was checked only in the emulator and the host tests);
* the boards without a BMM150 (V0.3).

On another board revision, check the axes like this: raising the top edge must give a positive pitch,
lowering the right side a positive roll, and the heading must grow when turning clockwise. Fix them with
`imu.axes` / `imu.mag_axes`, then make that the default in `bmi270.c`.
