# apps: Launcher, Settings, Files, System, Camera, Level (apps/launcher, settings, files, about, camera, level)

Owner: apps agent. Paths: `apps/launcher/**`, `apps/settings/**`, `apps/files/**`, `apps/about/**`,
`tests/host/apps/**`.

| App id | Title | What it does |
|---|---|---|
| `launcher` | Home | Hidden app, started by the UI manager. Big clock (with *Show seconds* the seconds are small, right of the minutes on the baseline; in 12-hour mode AM/PM sits above them), weekday and date, network line (WiFi bars + SSID + IP; *Wired LAN* + IP with a network icon while the default route is wired, `ak_net_wired`; when the line is too long the label is shortened — the SSID with "..", *Wired LAN* to *Wired* — never the address), battery line, and a carousel of every non-hidden app, the ELF apps of `/sd/apps` included (it calls `cz_elfapp_scan()` each time it starts and rebuilds the carousel when `cz_app_generation()` changes; see [elf.md](elf.md)). The clock is redrawn on the wall-clock minute, or just the seconds on every wall-clock second (`ak_ms_to_next`). |
| `settings` | Settings | Display, WiFi, Bluetooth, Sound, Keyboard, Terminal, SSH server, Power & battery, Date & time, Storage, Software update, App permissions, About. |
| `files` | Files | `/sd` browser: text and hex viewer, play audio, copy, cut, paste, rename, delete, new folder, info. |
| `about` | System | Live monitor: CPU load (idle-time delta), clock and temperature, memory, battery, uptime, threads (CPU %, stack). |
| `camera` | Camera | `apps/camera`. Full screen, black, laid out like a camera's display. On the left, the viewfinder: the 320x240 preview scaled to 212x159 at 15 fps, with an fps label, focus marks, an optional rule-of-thirds grid and an exposure band (shutter speed, ISO, AUTO). The fps label briefly shows "Saved IMG_0001.bmp", "No photos yet" or a save error instead. The right column has the clock and battery, the photo size (WxH, megapixels, three dots), a shutter button (red while saving), and the last photo's thumbnail with the photo count and file name. Enter or Space takes a photo (`cz_camera_capture` at the chosen size, `/sd/DCIM/IMG_NNNN.bmp`); Tab cycles full / half / quarter size (`camera.photo_size`); G toggles the grid; V opens the photo viewer: full screen, with the name and position on top and the size and file size below (24-bit and RGB565 BMP, scaled; Left/Right, D or Delete with confirmation). In the viewfinder every key acts once per press (a held V must not toggle the viewer, which closes and opens the camera each time); in the viewer only the browse keys repeat. V with no photos shows "No photos yet" and leaves the camera running. The camera is closed while the viewer is open, while the display sleeps and on exit. `.available = cz_camera_present`: hidden on the Cardputer Zero Lite, and `app camera` shows "No camera" there. |
| `level` | Level | `apps/level`. Reads the IMU at 20 Hz (`cz_imu_*`, no other timer). Three views, Tab / Left / Right: **Level** (a bubble in a ring; 30° tilt reaches the rim; "Level" within 1°; Enter stores the current position as zero, R resets), **Compass** (rotating dial, heading and cardinal, field strength, calibration state; Enter calibrates (not C, which is the right arrow there): up to 20 s of turning, the centre of a sphere fitted to the readings becomes `imu.mag_offset`), **Data** (accel / gyro / field / temperature and a 150-sample accelerometer graph). Movement counts as activity, so the display does not dim while the device is handled. `.available = cz_imu_present`: hidden on the Lite, "No motion sensor" there, and a clear message when the BMI270 configuration file is missing. |
| `recorder` | Recorder | `apps/recorder`. A list: *New recording*, the microphone (`recorder.source`) and its gain, then the files of `/sd/recordings`, newest first (at most 40). Enter records with the time and a level graph, Enter again saves; Enter on a file plays it with the player, D deletes it. Esc, HOME or leaving the app finishes the file, so the microphone never stays on unseen. |
| `remote` | Remote | `apps/remote`. An infrared remote control: presets for air conditioners (one screen, [ir.md](ir.md#air-conditioners)) and learned remotes: the list of `/sd/remotes/*.ir`, then the key pad of one: the 7 x 4 keys in the middle of the keyboard, where its rows are in line (by key code, so with text input on: F/Z/X/C are not arrows), a press sends (held: repeats, `cz_ir_send` with a callback that waits for the key's release; another key pressed meanwhile is sent next), a free key learns. Tab opens the button list: Enter sends, N / R learn, E renames, K changes the key, D deletes; every change is saved at once. The learning screen has the receiver on (30 s at most), shows the waveform and the protocol, and T sends the signal before it is kept. See [ir.md](ir.md). |

## Shared kit (`apps/about/appkit.h`)
The other three apps add `apps/about` through `module.json` `include`. The kit has these parts:
* `AK_HAVE(fn)` checks at run time that a symbol resolved (the build ignores unresolved
  symbols). Every call into another module is guarded with it, so the apps also run on a
  partial system.
* Portable helpers in `ak_util.c` (host-tested): sizes, durations, civil date maths, date
  parsing, paths, file types, natural sort, line wrapping, text detection.
* Drawing (`appkit.c`): alpha icons (12x12 `AK_IC_*` masks, generated), battery, signal bars,
  lock, toggle, meter, check, `ak_text_screen()` (full-screen wrapped text, used for keys and
  fingerprints).
* List pages (`ak_page_t`): rows of type action, nav, info, toggle, range, choice, header and
  meter. A meter row's `meter` says how it is coloured: `AK_METER_USAGE` (the default: CPU,
  memory, disk) turns the warning colour at 90 % and above, `AK_METER_LEVEL` (battery) at 15 %
  and below, and `AK_METER_CHARGING` is the "ok" colour, as the status bar's battery.
  Only the rows that changed are redrawn (row hash). Keys: Up/Down, PgUp/PgDn,
  Left/Right adjust (or back/enter), Enter/Space, Esc/Backspace, and letters jump to a row.
  Mouse (`ak_page_run` turns pointer events on while it runs): a click (press and release on the
  same row) selects the row and goes through the key path as Enter, so `on_key` still sees it. On
  a range or choice row, a click on the right 36 px of the value is Right, elsewhere in the
  value's half is Left. The wheel moves the selection; the right button and the "back" button are
  Esc.
  The page ticks for live values.
* `ak_job_run()` runs blocking calls (connect, scan, pair) in a worker thread. A progress box
  is shown meanwhile, and its message buffer is re-read every 80 ms, so it can be updated live.
  `ak_job_run_pct()` is the same with a real meter: the worker writes 0..100 into an `int` it is
  given (-1: the sliding block), for downloads and installs.
* Wrappers for `cz_ui_menu/confirm/message/input/toast`. Each has a fallback when gui is
  missing.
* `ak_about_build()`: the About rows, shared by Settings > About.

Assets: `python3 apps/launcher/tools/gen_assets.py [--preview build/apps/assets.png]` (PIL)
writes `apps/launcher/assets.c` (32x32 app icons, clock digits) and
`apps/about/ak_icons.c` (12x12 row icons). Both outputs are generated: do not edit them.
The clock digits are DejaVu Sans Condensed glyphs, 40 px tall in 44 px cells (baseline
`LX_DIGIT_BASE`), proportional with the side bearings inside the cells, colon centred on the
digits. `-` (the clock-not-set `--:--`) is the en dash, centred like the colon. The font archive is downloaded once into `build/fontsrc/` (SHA-256 checked); licence:
`apps/launcher/LICENSE-dejavu.txt` (Bitstream Vera licence, DejaVu changes public domain).
The launcher uses `app->icon` (RGB565 blit, key colour 0xF81F) when an app defines one.
Otherwise it uses a built-in icon matched by id (for example terminal, ssh, music, files,
settings, about), and as a last resort a big glyph on `app->color`.

## Settings keys written by Settings
Each key goes through the API of the module that owns it, and the change applies at once.
* Display: `display.brightness`, plus `cz_display_set_backlight`. `power.dim_s` and
  `power.sleep_s`, plus `cz_pm_set_timeouts`; dim is kept at or below sleep. Theme and accent
  go through `cz_theme_select` and `cz_theme_set_accent`, which save `ui.theme` / `ui.accent`.
  STATUS BAR: `ui.status_rssi` (WiFi signal in dBm) and `ui.status_volts` (battery voltage),
  then `cz_ui_statusbar_draw()` so the change shows at once. HDMI DESKTOP: `wm.enable`,
  `wm.scale` (Auto, 1x, 1.25x, 1.5x, 1.75x, 2x, 2.5x, 3x, 4x up to `cz_ui_desktop_info().max_pct`;
  the Enter menu lists the desktop size of each; saved with `cz_ui_desktop_set_scale`, which writes
  "1.5" and applies it), `wm.lowres` (disabled unless the scale is 2x or 4x and the firmware planes
  can scale up), `wm.lcd` and `wm.workspaces` (*Workspaces*, 1 (none) to 9), each followed by
  `cz_ui_desktop_apply()`. *Desktop size* is computed
  from the mode and the chosen scale, so it is right before the asynchronous rebuild has run.
* WiFi: uses the wifi manager only. That is `cz_wifi_set_enabled` (saves `wifi.enabled` and
  autoconnects), `cz_wifi_status` (never blocks), `cz_wifi_scan`, and `cz_wifi_connect`, which
  is followed by waiting for DHCP. `cz_wifi_save_network` stores the network as
  `wifi.net.N.*`. Saved networks come from `cz_wifi_saved_count/get`, and
  `cz_wifi_forget_network` removes one. The page also writes `wifi.autoconnect` ("Join saved
  networks"; turning it on runs `cz_wifi_autoconnect` as a job) and `wifi.powersave` (plus
  `cz_wifi_set_powersave`).
* Bluetooth: uses the stack's device cache (`cz_bt_devices`, `cz_bt_device_info`). Unpairing is
  `cz_bt_unpair`, and `bt.paired` is owned by bt. Power is `cz_bt_power` (saves `bt.enabled`)
  and the name is `cz_bt_set_name` (saves `bt.name`). Visibility is
  `cz_bt_set_discoverable`, which times out after `bt.discoverable_s`. Device actions are
  use as audio output (A2DP; first in the menu of an audio device), pair, connect, disconnect and
  forget. A scan lists audio devices first, then by signal; LE devices without a name are only counted.
  I on a device of either list opens *Device info*: dBm of the last scan (R scans again), and for a
  connected device the link's signal and quality (`cz_bt_link_info`, asked once a second while the page
  is open), audio format, where the volume is applied, dropouts, type, address.
  *Reconnect headphones* is `bt.audio_auto` (docs/modules/bt.md).
  *Audio output* (`st_audio_output_pick`, shared with Sound > *Output*) offers the local output, the
  paired audio devices and *Find Bluetooth audio...*, and turns Bluetooth on when needed. While Settings is pairing,
  the passkey or comparison code appears in the progress box (pairing handler). Device icons
  come from the class of device, or from the LE appearance.
* Sound: `audio.volume`, plus `cz_audio_set_volume`. *Output* names the current one (speaker,
  headphones or the Bluetooth device) and opens the audio output menu above. The test chime is synthesised (48 kHz).
* Keyboard: `input.repeat_delay_ms` (0 = off) and `input.repeat_rate_ms`. The keyboard driver
  reads them within 2 s. "Key click" is `audio.keyclick`, played by the UI on every key press
  (`gui/ui/ui.c`, docs/modules/audio.md). "Arrows without Fn" is `input.nav_keys` (default 1, see
  `cz_ui_set_text_input` in docs/modules/gui.md), read by the UI at every key press.
  "USB keyboard layout" is `input.ext_layout` (0 Auto, 1 US, 2 Japanese; drivers/input reads it
  with the repeat settings, docs/modules/input.md "External keyboards").
* Terminal: `term.cursor_blink`, `term.bold`, `term.scrollback`, `term.fullscreen`,
  `ssh.client.fullscreen`. They apply to new sessions.
* SSH server: `ssh.enabled` (`cz_sshd_start/stop`), `ssh.password` (unset = "cardputer", empty =
  keys only), `ssh.user` (empty = any). The page also shows the host-key fingerprint
  (`cz_sshd_fingerprint`), the authorized_keys count and the "My key" client key
  (`cz_ssh_pubkey`, or `cz_ssh_keygen` to create one).
* Power: `power.cpu_policy`, saved here because `cz_pm_set_cpu_policy` does not save. The page
  also shows battery, voltage, source, clock and temperature, and offers Restart and Power off
  (`cz_settings_save` runs first).
* Date & time: `time.tz_offset_min` (read by libc localtime) and `time.tz_min` (read by the
  status bar), always written together. Also `time.24h`, `time.seconds` (*Show seconds*: home
  screen and status bar), `net.ntp_auto` and `net.ntp_server`. The page rebuilds right after
  every wall-clock second (`ak_page_t.tick_on_second`), so its Time row changes together with the
  status bar. While the display is off, `ak_page_run` waits without a timeout (no rebuilds) and
  rebuilds once on the REDRAW of the wake: on the HDMI desktop every open Settings or System window
  would otherwise keep polling the battery gauge in sleep.
  "Sync now" calls `cz_sntp_sync`. Manual set calls `cz_wallclock_set` and `cz_rtc_set`.
* Storage: `cz_statfs("/sd")`. Shows a no-card state, and offers "Browse files", which launches
  `files`.
* App permissions (`st_perms.c`): the ELF apps with what each asks for as switches (`cz_elfapp_get`,
  `cz_elfapp_perms`, `cz_elfapp_set_perms`); a change counts from the app's next start.
* Software update (`st_update.c`): nothing is fetched until *Check for updates* (an `ak_job_run`
  around `cz_ota_check`; "Not connected to a network" without an address). Then: *Online* (version and
  build, or "up to date"), *Download and install* with the size when the build differs (the USB app's
  flow: tryboot check, confirm, `ak_job_run_pct` with the real download and install percentage,
  `cz_update_reboot`), *Source* (the index URL's host only, "(http)" when unauthenticated, so screenshots
  never show a repository name), and APPS: one row per app of the index, *Get SIZE*, *Installed* (tick),
  *Update SIZE* or *Needs newer OS* (disabled). Enter installs (confirm, download meter, toast), or offers
  Update / Open / Remove. The main menu's summary says "0.2 available" after a check found one. No
  setting is written; the source is `update.url` (docs/modules/update.md).

## Files
* Folders are listed first, sorted naturally. Each row shows a type icon and a size; hidden
  files are toggled with Ctrl+H. The app remembers the cwd and the selection.
* A name too long for its row ends in "..". When it is selected it scrolls instead: still for
  1 s, then 40 px/s to the left (as the Music app's title), round with a gap, 2 s still at the
  start. One step every 50 ms while it scrolls; no wakeups for short names or with the display
  off (the REDRAW on wake starts it again).
* The path bar shows the end of the path ("..", then the last part) and the item count (or
  "copied: NAME"). Both are fitted by their drawn width, so full-width (CJK) names, which are
  twice as wide as ASCII, no longer run over the count.
* Enter opens a folder or file. Text files open in the viewer (6x8 font with wrapping; S
  switches to 8x16; H switches to hex). Files of any size, with bounded memory (`pager.c`):
  a place is a byte offset, and a 128 KiB window around the screen is read, so End is as quick as
  Home. G goes to a line or a percentage (hex: an offset). Line numbers need the newlines counted from
  the start; that happens by itself for small files, else on "go to line" with a progress box (Esc stops it).
  Lines wrap by their drawn width, so Japanese text is not cut off. The file is open only while something is
  read: a changed file is read again at the same place, and a missing one is reported in the header. Audio files play with `cz_player_play_file`.
* Tab opens the action menu. "Play folder" uses `cz_player_play_dir(dir, recursive, start)`.
* Shortcuts: Ctrl+C/X/V copy, cut and paste (into the same folder makes "name copy.ext").
  Ctrl+R renames and Ctrl+N makes a new folder. Ctrl+D or Delete deletes (with a confirm).
  Ctrl+I shows info.
* *Eject SD card* in the action menu unmounts the card (after a question if files are open). Without a card the app
  waits for the redraw that `fs/media.c` requests when one is mounted (no polling); Enter looks for one.
* Copy and delete work on whole trees (`fops.c`). They report progress, Esc cancels, and a
  failed copy cleans up after itself. Copying a folder into itself is refused, and so is
  deleting `/` or `/sd`.

## Tests
* `sh tests/host/apps/run.sh`: host cc with ASan/UBSan. `test_appkit` passes 110 checks and
  `test_fops` passes 27 (POSIX shim).
* `sh tests/host/files/run.sh`: the viewer's pager against a plain wrap of the whole text, files that shrink
  or fail, and a made-up 4 GiB file.
* `run_all.py -k bt`: `bt.audio_output` drives Sound > Output from Bluetooth off to the simulated
  headphones, back to the speaker and to the headphones again.
* Emulator walkthroughs (scripts in `build/apps/*.run`, screenshots `build/apps/*.png`):
  * `czrun.py -k build/apps/kernel8.img [--sd img] [--net [--net-link-up]] --script F`
  * Test card: `python3 tools/mkimage.py --emu -B build/apps --no-firmware --extra SRC=/DEST`
  * The walkthroughs covered:
    * the launcher, letter jump, and HOME from nested pages
    * every Settings page, with and without an SD card
    * the WiFi scan → password → connect → IP flow, then saved networks and reconnect
    * the Bluetooth scan → pair (just-works, passkey, numeric) → A2DP output flow
    * theme and accent switching
    * creating the SSH client key and showing the host fingerprint
    * Files: view, hex, copy and paste (checked with `mtype`/`cmp`), rename, mkdir, delete,
      play a file and a folder, and the no-card screen
* `python3 tools/build.py -B build/apps -j4 --strict` is clean. None of the four apps leaves an
  unresolved symbol.

## Limitations
* Pairing auto-accepts numeric comparison, because the remote IO capability is not exposed. The
  code is shown so the user can compare it on the other device.
* Copy has no overwrite prompt: pasting onto an
  existing name gives it a unique name.
