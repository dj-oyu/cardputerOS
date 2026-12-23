# Using CardputerOS

## Keyboard

The Cardputer Zero keyboard has three layer keys: **Aa** (Shift), **Sym** (symbols) and **Fn**
(navigation, F-keys, media). Tap a layer key once for the next key only, twice to lock it, hold it
while typing for "shift-like" behaviour. The Sym / Caps / Fn LEDs show the active layer.
Full tables: [docs/modules/input.md](modules/input.md).

| Action | Keys |
|---|---|
| Arrow keys (inverted T) | **Fn + F** ↑ · **Fn + Z** ← · **Fn + X** ↓ · **Fn + C** → |
| Arrow keys where nothing is typed (launcher, menus, lists, settings) | **F** ↑ · **Z** ← · **X** ↓ · **C** → without Fn; **Aa + F/Z/X/C** types the letter. Text fields, Terminal, Python and SSH keep the letters. Settings > Keyboard > *Arrows without Fn* turns it off |
| Home / End / Page Up / Page Down | Fn + K / Fn + N / Fn + L / Fn + M |
| Delete | Fn + Backspace |
| F1 … F10, F11, F12 | Fn + 1 … 0, Fn + O, Fn + P |
| Escape / back | **Esc** (side button) |
| Back to the launcher (HOME) | **Fn + Esc** (on an HDMI monitor: the Apps menu) |
| Play-pause / previous / next track | Fn + Q / Fn + W / Fn + E |
| Mute / volume − / volume + | Fn + A / Fn + S / Fn + D |
| Brightness − / + | Fn + U / Fn + I |
| Symbols `! @ # …` | Sym + 1 … 0, Sym + letters (see input.md) |
| Ctrl / Alt shortcuts | hold Ctrl / Alt like on a PC (Ctrl + C interrupts a command) |

Holding a key repeats it after 0.4 s (settings `input.repeat_delay_ms`, `input.repeat_rate_ms`).
A USB keyboard works too: see [USB keyboard](#usb-keyboard).

## The launcher and apps

After power-on the launcher shows one tile per app. Move with the arrow keys, open with **Enter**,
return with **Fn + Esc** (HOME). The status bar (top line) shows the time, WiFi/Bluetooth state and
the battery level.

Type the first letter of an app's name in the launcher to jump to it (F, Z, X and C are arrows
there: use Aa + the letter). The launcher remembers the last app you opened. Every app follows
the same rules: **Esc** goes back one level, **Fn + Esc**
returns to the launcher, the bottom line lists the keys of the current screen, and in lists you can
type a letter to jump to the next entry starting with it.

| App | What it does |
|---|---|
| **Settings** | Display (brightness, status bar: WiFi dBm, battery voltage), WiFi (scan, connect, forget), Bluetooth (on/off, scan, pair, audio output), Sound (volume, output: speaker or Bluetooth headphones), Keyboard (repeat delay/rate, key click, USB keyboard layout), Terminal (cursor), SSH server (on/off, password, keys), Power & battery (dim/sleep timers), Date & time (time zone, 24 h, show seconds), Storage, Software update (new versions and apps from the internet, see [Online updates and apps](#online-updates-and-apps)), App permissions (what [apps from the card](#apps-from-the-sd-card) may use), About |
| **System** | CPU load and clock, temperature, memory, battery voltage, uptime and a live thread list (`S` changes the sort order) |
| **Files** | Browse the SD card; Enter opens a folder, plays audio files and playlists or shows text files of any size (G = go to a line or percentage, H = hex view). Tab opens a menu, also to eject the SD card. A selected name too long for the row scrolls. Ctrl+C / X / V copy, cut, paste; Ctrl+R rename; Ctrl+N new folder; Ctrl+D or Delete deletes; Ctrl+H shows hidden files |
| **Music** | Plays MP3, FLAC, ALAC, Ogg Vorbis, Opus, AAC (`.m4a`, `.aac`) and WAV from `/sd/music` (sub-folders included) and `.m3u` playlists: track list, *Play all*, now-playing screen with the cover picture, progress, spectrum, shuffle and repeat. Playback continues while the display is off and in other apps (Fn + Q/W/E control it anywhere) |
| **Terminal** | The command shell (below) in a VT100 terminal; Fn + K is a normal key here, use Fn + Esc for HOME. Copy and paste: [below](#copy-and-paste-in-the-terminal). Japanese text (kana, kanji, half-width katakana) shows in two columns with the 8x8 Misaki font |
| **Python** | Python 3 REPL (MicroPython) on the screen; files on `/sd`, `os.system()` for shell commands. Ctrl+D or `exit()` returns to the launcher; Fn + Esc also stops a running program — see [Python](#python) |
| **SSH** | SSH client: *New connection* (`user@host:port`) and up to 16 saved hosts (Connect / Edit / Delete; passwords are never saved), password or key login (create a key with `ssh-keygen` in the shell) |
| **USB** | *Connect to PC*: the SD card becomes the USB drive `CARDPUTER` on a PC (USB switch on Slave, right USB-C port); software updates (*Install update*, *Previous version*), running version / build / slot — see [Updates over USB](#updates-over-usb) |
| **Camera** | Full-screen viewfinder with auto exposure and white balance, the shutter speed, ISO and fps; on the right the photo size, the shutter and the last photo. **Enter** (or Space) takes a photo into `/sd/DCIM/IMG_0001.bmp`, … ; **Tab** changes the photo size; **G** shows a grid; **V** opens the photos (Left/Right browse, **D** deletes). See [Camera and motion sensor](#camera-and-motion-sensor) |
| **Level** | Spirit level (bubble, pitch and roll; **Enter** sets the current position as zero, **R** resets), compass (**Enter** calibrates), raw sensor data with a graph. **Tab** switches between the three views |
| **Recorder** | Records a microphone to `/sd/recordings` (WAV, 48 kHz mono): the built-in one, a wired headset's or that of Bluetooth headphones (*Microphone: Auto* takes what is connected), with adjustable gain. **Enter** starts and saves a recording, or plays the selected one; **D** deletes it. Leaving the app ends the recording |
| **Remote** | An infrared remote control. Air conditioners of eight makers have presets with temperature, mode and fan. It also learns: *New remote* > *Learn from a remote control*, then a free key takes over a button of your own remote controls (TV, light, air conditioner). The screen shows the 7 x 4 keys in the middle of the keyboard as a grid, and each **key** sends its button at once and repeats it while held. **Tab** opens the button list to edit them. See [Infrared remote control](#infrared-remote-control) |

The **power button**: short press turns the display off/on (music keeps playing), hold it for 1.5 s
for the power-off / reboot dialog.

Camera and Level appear only on a device that has the camera or the motion sensor: the
**Cardputer Zero Lite** has neither, and its launcher leaves both out (`app list` shows them as
"no hardware").

### Apps from the SD card

Apps can also come from the card: every `*.elf` file in `/sd/apps` that is a CardputerOS app gets a
tile in the launcher, after the built-in apps. Copy one there (USB drive mode, `scp`, a card reader, or
`python3 tools/czterm.py put app.elf /sd/apps/app.elf`) and go back to the launcher: it looks at the
folder each time it shows. Delete the file to remove the app. The card made by `tools/mkimage.py`
carries the example app **Hello** (arrows move a dot, Space changes its colour, Enter opens a
dialog).

An app from the card runs apart from the system: it cannot reach the memory of the kernel or of other
apps, nor the hardware, and when it crashes or hangs, it ends alone. By itself an app has its window,
sound, the motion sensor, its own settings and a folder of its own (`/sd/apps/data/ID`). For the network,
your files, the microphone, the camera and the clipboard it needs your permission. It asks at its first
start (**No** is preselected; with No it starts without them), and Settings > *App permissions* changes the
answer later, from the app's next start. Even with permission for your files, an app never gets to
`/sd/system` (passwords, keys), other apps or their data, and cannot change what the device boots from, nor
write scripts, updates or apps outside its folder. An app can still draw what it likes in its window: do not
type passwords into an app you do not trust.

Apps must be built for the app version this system has (apps made before permissions need a rebuild) and for
functions it knows; otherwise starting one shows a message, and `elf` lists the error. Shell: `elf perms [ID]`
shows permissions, `elf allow ID all|none|ask|PERMISSION...` sets them (`net`, `files-read`, `files`, `mic`,
`camera`, `clipboard`; `ask`: ask again at the next start), `elf reset ID` forgets an app's permissions and settings. `elf` lists the
apps and refused files, `elf info FILE` checks a file without running it, `elf scan` reads the folder
again, `elf run ID|FILE` starts an app (a copy that is running is quit first, so a file just replaced
starts anew), `app quit ID` ends a running app.

Apps published with a release are installed from the internet: Settings > *Software update* >
*Check for updates* lists them (*Get*, *Installed*, *Update*), or `pkg` in the shell (`pkg install
ID`, `pkg remove ID`, `pkg upgrade`); see [Online updates and apps](#online-updates-and-apps).

Writing apps: the SDK (`cardputeros-<ver>-<date>-sdk.zip` next to each release, or `make sdk`) has
the headers, make rules, a template and the example; `make run` in an app's project copies it to the
device over the USB console or SSH and starts it. Its guide: [sdk/README.md](../sdk/README.md).

## Shell (serial console, Terminal app, SSH)

The same command shell is available on the serial console (115200 8N1 on GPIO14/15, or the QEMU
console), in the Terminal app and over SSH. `help` lists all commands, `help <cmd>` explains one.
Line editing: Tab completes, Up/Down history, Ctrl+A/E/K/U/W/L, Ctrl+C interrupts, Ctrl+Z stops
(see [Jobs](#jobs)).

Most useful commands (all of them: `help`):

| Area | Commands |
|---|---|
| SD card | `sd` (state and partitions), `sd eject [-f]` (before you pull it out), `sd mount [sd0pN]`, `cfg adopt` (save the settings on another card) |
| Files | `ls [-l] [-h]`, `cd`, `pwd`, `cat`, `head [-n N]`, `tail [-n N]`, `grep [-ivnclqF] [-e PAT]`, `sort [-nruf]`, `wc [-lwc]`, `cp [-r]`, `mv`, `rm [-r]`, `mkdir [-p]`, `rmdir`, `touch`, `stat`, `df`, `hexdump`, `edit FILE` (full-screen editor, ^S save, ^Q quit, ^K cut, ^V paste), `clip` (print the clipboard; `cmd \| clip` fills it) |
| Music | `play [file\|dir\|list.m3u]`, `pause`, `stop`, `next`, `prev`, `np`, `queue` / `queue save FILE.m3u8`, `seek`, `shuffle`, `repeat`, `music` (open the app), `audio vol 0-100` |
| WiFi | `wifi on\|off`, `wifi scan`, `wifi connect <ssid> [password]`, `wifi status`, `wifi list`, `wifi forget`, `wifi restart`, `ifconfig`, `ping [-4\|-6] [-c n] host`, `nslookup`, `ntp`, `netstat`, `mdns` (the `.local` name), `wget [-k] URL [-O FILE]`, `curl [-k] [-i\|-I] [-X METHOD] [-H LINE] [-d DATA] [--compressed] URL [-o FILE]` (HTTP and HTTPS), `tls [-2\|-3] HOST[:PORT]` (handshake test), `tls ca` (trusted certificates) |
| Bluetooth | `bt on\|off`, `bt scan [seconds]`, `bt devices`, `bt pair\|connect\|disconnect <dev>`, `bt audio <dev>\|off`, `bt name`, `bt discoverable` |
| Microphone | `mic status`, `mic level [seconds] [source]`, `mic rec FILE [seconds] [source]`, `mic gain DB [source]`; sources: `auto`, `built-in`, `headset`, `bluetooth` |
| SSH | `ssh [-p port] [user@]host [cmd]` (client, `~.` quits), `sshd start\|stop\|status`, `ssh-keygen`; from a computer: `ssh`, `sftp`, `scp` |
| Settings | `set KEY VALUE`, `get KEY`, `cfg list` / `cfg get` / `cfg set` / `cfg unset` |
| USB & updates | `usb` / `usb drive` (SD card as a USB drive, Ctrl+C stops) / `usb stop`, `update status`, `update check`, `update apply [FILE]`, `update rollback`; online: `update online`, `update fetch [--apply]`, `pkg [list\|install ID\|remove ID\|upgrade]` |
| USB host, wired LAN, mouse, keyboard | `lsusb [-v]`, `usbhost` (status) / `usbhost check` / `usbhost start` / `usbhost stop`, `ifconfig` (`eth0`), `hid [-v]` (USB keyboards and mice; `-v`: the report layout and the last report), `mouse` (cursor and the last movement; `mouse click`, `mouse move DX DY [STEPS MS]`... drive it without one), `kbd` (keyboards: USB layout, lock keys; `kbd log on` logs every key) |
| System | `version`, `uname -a`, `uptime`, `free`, `ps`, `top`, `dmesg`, `hwinfo`, `sdinfo`, `battery`, `power`, `cores`, `date`, `lcd`, `kbd`, `app list` / `app <id>` / `app quit <id>`, `elf` (apps from `/sd/apps`: `elf info FILE`, `elf scan`, `elf run ID`, `elf kill ID`), `panic` (the last crash; `panic reboot S`), `reboot`, `poweroff` |
| Camera, motion sensor | `camera` (info), `camera snap [FILE] [WxH] [gray] [Nfps]`, `camera stream [N] [WxH] [gray] [Nfps]`; `imu` (info), `imu read`, `imu watch [ms]` (Ctrl+C stops) |
| Infrared | `ir` (state), `ir recv [-r] [SECONDS]` (show what a remote control sends; `-r`: the durations), `ir send PROTOCOL ADDR CMD [N]`, `ir send FILE.ir [BUTTON [N]]` (no button: list them), `ir ac BRAND on\|off MODE TEMP FAN` (air conditioner, `ir ac daikin on cool 26 auto`), `ir test` (send and receive the reflection) |
| Jobs | `cmd &`, `jobs [-l]`, `fg [%n]`, `bg [%n]`, `kill %n`, `wait [%n]`, `disown [%n]`, `nohup cmd &` |
| Scripting | `sh FILE` / `sh -c '...'`, `source`, `echo`, `env`, `export`, `sleep`, `true`, `false`, `history`, `python [FILE \| -c CODE \| -m MOD]` |

Syntax: `cmd; cmd && cmd || cmd`, pipes `cmd | cmd`, `> file`, `>> file`, `< file`, `NAME=value`,
`$NAME`, `$?`, quotes, `\` escapes and `#` comments. Unquoted `*`, `?` and `[abc]` match file names
(`ls /sd/music/*.flac`, `rm /sd/tmp/x?.txt`); a pattern that matches nothing stays as it is. The
commands of a pipeline (up to 8) run at the same time, each one's output feeding the next one's
input (`ls -l | grep mp3 | wc -l`, `dmesg | tail -n 20`).

### Jobs

`wget https://example.com/a.zip &` runs in the background and gives the prompt back; a message says when it is done.
**Ctrl+Z** stops the command in the foreground: `bg` lets it go on in the background, `fg` brings it back.
`jobs` lists them, `kill %1` ends one, `wait` waits for all. Pipelines and lists (`a && b &`) are one job.

Commands stop or end only where they look for it (when they read a key, sleep, print or check for Ctrl+C), so a few
react late. Python and `ssh` get Ctrl+Z themselves. A background job that needs the keyboard stops until `fg`.
Closing the Terminal app or the SSH session ends its jobs; `nohup cmd &` or `disown` keeps one going without output.

### Copy and paste in the Terminal

This works in the Terminal, SSH and Python apps. **Fn + Y** (or Ctrl + Aa + C) starts the copy mode, **Fn + V** (or
Ctrl + Aa + V) pastes.

**Aa + Fn + Z / C** (Shift + ← / →) selects right away from the cursor, as in a text editor; Shift + Home / End to the start /
end of the line, with Ctrl by words. After the first step the arrows go on without Aa and Fn, also up and down.
**Enter** copies, **Esc** leaves. Full-screen programs (`edit`, vim) get these keys themselves.

| In copy mode | |
|---|---|
| F Z X C or the arrow keys, PgUp/PgDn, Home/End | move the cursor, also into the history (Ctrl + ←/→: by words) |
| Space · W · L · A | select from here · words · whole lines · everything |
| Enter (or Y) | copy and leave |
| Esc | drop the selection, then leave |

With a mouse in the Terminal and SSH apps: drag to select (this copies), double click for a word, triple click for a line,
middle button to paste.
Text with several lines asks before it is pasted, because each line end works like Enter (`set term.paste_confirm 0`
turns the question off). `set term.osc52 1` lets programs, also on SSH hosts, put text on the clipboard; it is
off because the next paste would then be theirs.

Sizes count in units of 1024 and say so: KiB, MiB, GiB (`ls -lh`, `df`, `top`, `free`, and the Files,
Settings and System apps).

## Python

The **Python** app opens a Python 3 REPL (MicroPython). `python` starts the same REPL in any
shell: the Terminal app, the serial console or SSH. `python file.py args…` runs a script and `python -c '…'` runs code. `python -m mod` runs
a module from `/sd/lib`. Ctrl+C interrupts, and Ctrl+D (or `exit()`) leaves. Files on `/sd` and
`/tmp` work with `open()` and `os`; `os.system('ls')` runs a shell command. `help()` explains the
keys, and `help('modules')` lists the modules. Details: [docs/modules/python.md](modules/python.md).

```
user@cardputer:/sd$ python
>>> import os, json
>>> json.dumps(os.listdir('/sd/music'))
>>> with open('/sd/notes.txt', 'w') as f: f.write('hello\n')
```

## HTTPS and certificates

`wget` and `curl` fetch `http://` and `https://` addresses; online updates use the same client. HTTPS
checks the server's certificate against the root certificates in `/sd/system/certs` (the release
card carries Mozilla's list as `ca-bundle.pem`; add your own `.pem` or `.crt` files there and run
`tls ca reload`). The check needs the right time, which comes from the network (`ntp`) after WiFi
connects. `-k` skips the check for a single command (`wget -k`, `curl -k`, `tls -k`).

TLS 1.3 and 1.2 are supported; `tls HOST` shows which one a server uses (`-2` and `-3` allow only that version).

`curl` can also send data:

| Option | |
|---|---|
| `-d 'a=1&b=2'`, `-d @FILE` | send a form (POST); `@FILE` reads it from a file without its line ends |
| `--data-binary @FILE` | send a file as it is |
| `-X METHOD` | another method: `PUT`, `DELETE`, `PATCH`, ... |
| `-H 'Name: value'` | add a request header; may be repeated |
| `-I`, `-i` | only the response headers (`HEAD`); the headers and the body |
| `--compressed` | let the server compress the answer (gzip, deflate) |

## Online updates and apps

With WiFi (or wired LAN) connected, Settings > **Software update** > *Check for updates* looks for
a newer CardputerOS and for apps on the internet. *Download and install* fetches the new version,
checks it and installs it the fail-safe way described below (trial boot, the previous version
comes back if the new one fails); the apps listed under APPS install with **Enter** (*Get*), and an
installed one can be updated, opened or removed. Shell: `update online` shows what is there, `update
fetch` downloads the new version into `/sd/update` (`update fetch --apply` also installs it), `pkg`
lists the apps, `pkg install ID` / `pkg remove ID` / `pkg upgrade` manage them.

Where it looks: the latest release of the GitHub repository the system was built from (a build
remembers it), file `cardputeros-index.txt`. Set `update.url` to use another place (any HTTPS or
HTTP address of such an index, made by `tools/mkupdate.py --index`). Nothing is fetched until you
ask. Everything is checked before it is used: the index comes over HTTPS with the server's
certificate checked, and every file must have the size and SHA-256 the index gives. With a plain
`http://` address nothing proves where the files come from; the shell warns about it and the page
shows *(http)*. Apps run with the same rights as the system: install only those you trust.

## Updates over USB

New versions come as one file, `cardputeros-<ver>-update.czu` (`make release`). Installing is
fail-safe: the new kernel is written next to the running one (slot A `kernel8.img`, slot B
`kernel8b.img`) and started once on trial; only when it runs properly (about 10 s with the
launcher up) it becomes the default. If it crashes, hangs or the power fails during the trial,
the previous version starts again by itself and reports *Update failed*.

1. Set the Cardputer Zero's USB switch to **Slave** and connect its **right USB-C port** to the PC.
2. **USB** app → *Connect to PC* (Terminal: `usb drive`). Music stops; the card shows up on the
   PC as `CARDPUTER`.
3. On the PC run `python3 tools/usbupdate.py cardputeros-<ver>-update.czu` — or copy the file to
   the drive and eject it.
4. The device mounts its card again and asks *Update CardputerOS 0.1 → 0.2?*: **Yes** installs
   (check, write, verify) and restarts. *Install update* in the USB app or `update apply` do the
   same later; a `.czu` file copied with a card reader is offered at the next boot.

`update status` shows the running version, build id and slot, the other slot and the last update.
*Previous version* (`update rollback`) switches back to the other slot. From a PC, `os.txt` on the
card selects the slot (`kernel=kernel8.img` or `kernel=kernel8b.img`).

## Settings

**SD card.** FAT32 or exFAT, with an MBR or GPT partition table. You can take the card out while the device
runs: choose *Eject SD card* in the Files app (Tab) or run `sd eject` first, so nothing is lost. A new card is
found when something needs it, when the display wakes, or with `sd mount`. Settings are saved only on the card they came from;
`cfg adopt` moves them to the one in the slot.

Settings are stored in `/sd/system/settings.ini` on the SD card (also editable on a PC) and changed
in the Settings app or with `set KEY VALUE` / `get KEY` in the shell.

| key | default | meaning |
|---|---|---|
| `display.brightness` | 60 | backlight 0–100 |
| `power.dim_s` | 20 | seconds without input before the display dims |
| `power.sleep_s` | 60 | seconds before the display turns off (any key wakes it) |
| `power.cores` | 4 | cores that heavy computations (camera pictures, shrinking the HDMI desktop) may use, 1 to 4. One with the `powersave` policy or at 10 % battery and below, two when the chip is at 75 °C or hotter. A change takes effect within a minute; `cores` shows the state, `cores bench` the speed |
| `audio.volume` | 50 | speaker / headphone volume 0–100 |
| `wifi.enabled` | 1 | WiFi radio on at boot (powers down after 120 s idle without a saved network) |
| `wifi.autoconnect` | 1 | join known networks automatically |
| `bt.enabled` | 0 | Bluetooth radio on at boot |
| `bt.name` | Cardputer | Bluetooth device name |
| `bt.audio_auto` | 1 | reconnect the headphones used last (Settings > Bluetooth > *Reconnect headphones*) |
| `bt.absvol` | 1 | the volume keys set the headphones' own volume; 0 = scale the sound on the Cardputer |
| `bt.codec` | auto | sound to Bluetooth headphones: `auto` = AAC when they have it, else SBC; `sbc` = always SBC (Settings > Bluetooth > *AAC sound*) |
| `bt.mic` | automatic | `1` offers the microphone of Bluetooth headphones, `0` does not. Without the setting it is off only when the card lacks `firmware/brcm/BCM4343A2-0071.hcd` (cards made before 0.2.3): with the older patch the Bluetooth chip stops working when the microphone is used |
| `audio.mic_gain` / `audio.headset_gain` | 24 | gain of the built-in / wired headset microphone in dB, 0–42 in steps of 3 |
| `audio.headset` | ctia | wiring of a headset plug: `ctia` (most) or `omtp` (some older ones), if its microphone stays silent |
| `recorder.source` | 0 | the Recorder's microphone: 0 = automatic, 1 = built-in, 2 = headset, 3 = Bluetooth |
| `ssh.enabled` | 1 | SSH server on port 22 |
| `ssh.password` | cardputer | SSH password — **change it** |
| `ssh.sftp` | 1 | SFTP and scp from a computer (`sftp cardputer@cardputer.local`); they start in `/sd` |
| `net.hostname` | cardputer | the device's name on the network: DHCP, and `cardputer.local` for mDNS |
| `net.mdns` | 1 | answer for `HOSTNAME.local` and announce the SSH and SFTP servers on the local network |
| `net.ipv6` | 1 | use IPv6 where the network has it (0 = IPv4 only; from the next connection on) |
| `net.ipv6_id` | stable | the device's part of its IPv6 addresses: `stable` (its own in every network), `random` (new at every connection) or `mac` (shows the MAC address) |
| `net.ipv6_inbound` | 0 | 1 = accept connections over IPv6 (SSH) from the whole internet, not only from the local network. Change `ssh.password` first |
| `audio.keyclick` | 0 | a short click on every key press (Settings > Keyboard > *Key click*); also while music plays, but not for the key that wakes the display. After a few quiet seconds the first click comes a little late (the sound chip powers up) |
| `kernel.panic_reboot_s` | 10 | after a crash, restart after this many seconds, 1–15 (0 = stay on the crash screen); not after 3 crashes in a row within 2 minutes of booting. `panic` in the shell shows the last crash |
| `update.url` | (empty) | where online updates look for the release index (empty: the latest release of the repository the build came from) |
| `time.tz_offset_min` + `time.tz_min` | 540 | time zone, minutes east of UTC (540 = JST); set both (the Settings app does) |
| `time.24h` | 1 | 24-hour clock |
| `time.seconds` | 0 | show seconds in the home-screen clock and the status bar (Settings > Date & time > *Show seconds*) |
| `ui.status_rssi` | 0 | show the WiFi signal in dBm next to the bars in the status bar (Settings > Display > *WiFi signal in dBm*) |
| `ui.status_volts` | 0 | show the battery voltage next to the percentage in the status bar (Settings > Display > *Battery voltage*) |
| `usb.console` | 0 | USB serial console for a PC on at boot (USB switch on Slave, right USB-C port) |
| `usb.host` | 1 | USB host mode (wired LAN, USB-A) when the USB switch is on Host at boot |
| `camera.photo_size` | 0 | Camera app photo size: 0 = full (1280x960), 1 = half, 2 = quarter (the app's **Tab** key) |
| `camera.hflip` / `camera.vflip` | 0 | mirror / turn the camera image upside down |
| `camera.ae` / `camera.awb` | 1 | automatic exposure / white balance (0 = keep the current values) |
| `camera.ae_target` | 46 | auto exposure brightness target (8–160, linear; higher = brighter pictures) |
| `camera.wb` | (empty) | fixed white balance gains `R,B` (e.g. `1.8,1.4`), turns automatic white balance off |
| `camera.test_pattern` | 0 | sensor test pattern (2 = colour bars), for checking the camera |
| `camera.probe` | 1 | look for a camera at boot (0 = never power it) |
| `camera.clock_khz` | 20000 | the camera module's clock in kHz; change it only for a module with another oscillator (24000 for most IMX219 boards), or frame rates and shutter speeds are off |
| `imu.mag_offset` | (empty) | compass calibration `x,y,z` in µT (written by Level > Compass > **Enter**) |
| `imu.axes` / `imu.mag_axes` | `x,y,z` | how the sensor chip's axes map to the device's (e.g. `-y,x,z`) |
| `imu.config` | `/sd/firmware/bosch/bmi270-config.bin` | the BMI270's configuration file (on the card from the release image) |
| `wm.enable` | 1 | show the desktop on an HDMI monitor when one is connected |
| `wm.scale` | 0 | desktop scale on HDMI, 1–4, decimals allowed (`1.5`, `1.25`; 0 = automatic: 2 at 1080p, 1 at 720p); Settings > Display > *Scale (HiDPI)* |
| `wm.lowres` | 0 | draw the desktop at half the monitor's resolution and let the display hardware scale it (less work, softer text; scale 2 or 4 only) |
| `wm.lcd` | 1 | mirror the focused window on the built-in screen while the desktop is on HDMI (0 = a static card) |
| `wm.workspaces` | 4 | workspaces on the HDMI desktop, 1–9 (1: none, no pager); Settings > Display > *Workspaces* |
| `term.reflow` | 1 | Terminal and SSH on the HDMI desktop: a larger window has more columns and rows (0 = larger text, always 53 columns) |
| `wm.buffers` | 3 | picture buffers for the HDMI desktop, 1–3: with 2 or 3 the monitor never shows a half-drawn picture (no tearing while you drag a window); 1 saves 8 MB at 1080p |
| `font.vector` | 1 | smooth TrueType text on HDMI (DejaVu fonts in `/sd/system/fonts`); 0 = enlarged pixel fonts |
| `mouse.speed` | 5 | how fast the mouse arrow moves, 1 (slow) to 10 (fast) |
| `input.ext_layout` | 0 | layout of USB keyboards: 0 = automatic (Japanese when the keyboard says so or one of its Japanese keys is pressed, else US), 1 = US, 2 = Japanese (JIS); Settings > Keyboard > *USB keyboard layout* |
| `font.cjk` | (empty) | a Japanese/Chinese/Korean `.ttf`/`.otf` you copied to `/sd/system/fonts` (by default the first non-DejaVu font there) |
| `font.cache_kb` | 2048 | memory for rendered glyphs |

## WiFi

WiFi is on by default; without a saved network nearby the radio powers itself down after 120 s
idle (battery). Pick a network in Settings → WiFi and enter the password, or use the shell:

```
wifi on
wifi scan
wifi connect "MyNetwork" "secret"
ifconfig
```

If the WiFi chip stops working (nothing goes out for 10 s although there is something to send),
the system restarts the radio and rejoins the network by itself; this takes about 20–30 s.
`wifi restart` does the same by hand. `wifi info` shows how often it happened.

## Wired LAN (USB host mode)

The Cardputer Zero's RJ45 port is a USB Ethernet chip on the internal USB hub. The hub's other ports
are the USB-A port, the left USB-C port and the HAT connector.

1. Set the **USB switch to Host** (the green light comes on) and plug in the LAN cable. The switch
   is read at power-on. With the USB serial console on (`usb.console=1`) and a PC on the cable, a
   later move is noticed by itself; otherwise run `usbhost check` in the Terminal app (or restart).
2. The adapter appears as `eth0` and gets an address by DHCP: `ifconfig`. It takes about 8 seconds
   after the switch moves (most of it is the cable negotiating). A wired connection is preferred
   over WiFi for outgoing traffic. The home screen shows *Wired LAN* (or *Wired*) and its address,
   and the status bar a small network icon. SSH works over it like over WiFi.
3. `lsusb` lists what is on the hub, and `usbhost` shows the state (link, speed, frames, errors).

With the switch on Host the right USB-C port is not connected: no USB drive, no USB serial console.
Moving the switch back to Slave stops host mode and brings the console back if it was on. With the
console on, a computer that goes to sleep sees the Cardputer disconnect and reconnect once: the
Cardputer checks whether the switch moved to Host. Other
USB Ethernet adapters of the CDC ECM kind work on the USB-A port as well, and so do a **USB mouse**
and a **USB keyboard** (below). While host mode runs, the hub and the
LAN chip are powered: set the switch to Slave when you do not need them, to save battery.

## Mouse

Set the USB switch to **Host** and plug a USB mouse, trackball or tablet into the USB-A port (or the
left USB-C port with an adapter). `hid` in the shell shows it.

* **Built-in screen.** A small arrow appears when the mouse moves and hides after 4 seconds or at
  the next key press.
  * Lists (Settings, System, the USB app, menus): a click opens the row under the arrow or flips
    its switch. On a slider or choice, a click on the right end of the value steps it up, a click on
    the rest of the value steps it down.
  * The wheel moves the selection; the right button goes back (like Esc).
  * The home screen: the wheel turns the apps, a click on a side icon brings it to the middle, a
    click on the middle one starts it.
  * Other apps get the wheel as ↑/↓ (the Terminal scrolls its history).
* **HDMI desktop.** The mouse works like on a computer:
  * Drag an edge or a corner to give the window any size. The app's screen grows and shrinks with
    it (it keeps its proportions; bars fill the rest). Terminal and SSH windows get more columns and
    rows instead.
  * Drag a title bar to move the window; double-click it to maximise or restore. The three marks
    at its right minimise, maximise and close.
  * A click on a window brings it to the front, and the app inside gets the click.
  * Task bar: a click on a window's button brings it up (or minimises it if it is in front). The
    Apps button, or a right click on the desktop, opens the Apps menu.
  * The wheel scrolls the window under the arrow.
* `mouse.speed` (1–10, default 5) sets how fast the arrow moves. At 5, one step of the mouse moves
  one pixel of the monitor, and fast movements go further (by speed, the same however often the
  mouse reports). A mouse set to a high resolution (dpi) is therefore fast: lower `mouse.speed`, or
  the mouse's dpi. A click while the screen is off only wakes it.
* To find a mouse's resolution: move it 10 cm in a straight line, then run `mouse` in the shell. It
  shows the last movement: the counts across (or down) divided by 3.94 is its dpi. It also shows how
  many reports the mouse sent and how far apart.
* Battery: an idle mouse costs a little CPU (it is asked for news about 16 times a second); unplug
  it, or set the switch to Slave, when you do not use it.

## USB keyboard

Set the USB switch to **Host** and plug a USB keyboard into the USB-A port (or the left USB-C port
with an adapter). It works next to the built-in keyboard and a mouse. `hid` in the shell shows it,
`kbd` its layout and lock keys.

* The keys work as on a PC: letters, symbols with Shift, arrows, Home / End / Page Up / Page Down,
  Delete, Insert, F1–F12, the number pad (Num Lock is on at the start), Caps Lock, Ctrl and Alt
  shortcuts, the media, volume and brightness keys. A held key repeats like on the built-in keyboard
  (Settings > Keyboard).
* **Esc** goes back. **HOME** (the launcher; the Apps menu on an HDMI monitor): tap the
  **Windows / Command key** alone, or press Windows + Esc. Windows + another key is Fn + that key.
  While the screen is off, the first key (the Windows key too) only turns it on.
* F, Z, X and C stay letters everywhere (the keyboard has arrow keys): in the launcher and in lists
  they jump to the entry with that letter. Home is a normal key in every app (in the Terminal: the
  start of the line).
* **Layout.** Settings > Keyboard > *USB keyboard layout* (`input.ext_layout`): *Auto* uses the
  Japanese (JIS) layout when the keyboard reports itself as Japanese, or once one of its Japanese
  keys (変換, 無変換, カタカナ/ひらがな, ¥, ろ) is pressed, and the US layout otherwise; *US* and
  *Japanese (JIS)* force one. There is no Japanese input method: 半角/全角, 変換 and 無変換 type
  nothing.
* The Caps Lock, Num Lock and Scroll Lock lights follow the lock keys (shared by all USB keyboards;
  the built-in keyboard keeps its own Caps Lock).
* Battery: like a mouse, an idle keyboard is asked for keys about 16 times a second.

## Bluetooth keyboard and mouse

Put the keyboard or mouse in pairing mode, then Settings > Bluetooth > *Scan for devices* > *Pair*. If it asks for a code,
type the six digits shown on the Cardputer on the new keyboard and press Enter. Both classic Bluetooth and
Bluetooth LE devices work. They act like USB ones (see above); the keyboard layout is US.

* After that they connect by themselves when you press a key or move them, as long as Bluetooth is on. Some LE devices
  change their address for privacy: connect those from *Paired devices*.
* Only keyboards and mice you paired or connected from the Cardputer can type on it.
* A paired LE device that is switched off costs a little battery, because the radio keeps listening for it.

## SSH

With WiFi or wired LAN connected, log in from a computer:

```sh
ssh cardputer@<ip-address>          # password = ssh.password (default "cardputer")
```

Copy files with `sftp cardputer@<ip-address>` or `scp file cardputer@<ip-address>:/sd/music/`;
both start in `/sd`. On the local network the device is also `cardputer.local` (mDNS, the name is
`net.hostname`), and it announces its SSH and SFTP servers there, so clients that browse the
network list it.

For key login copy your public key to `system/ssh/authorized_keys` on the SD card (one key per line).
The host key is generated on first start (`system/ssh/ssh_host_ed25519_key`). In the emulator the
guest's port 22 is forwarded to `127.0.0.1:2222`.

## Music

Copy `.mp3`, `.flac`, `.ogg`, `.opus`, `.m4a` (AAC or ALAC), `.aac` or `.wav` files into `music/` on the SD card.
For Bluetooth headphones, put them in pairing mode and choose Settings > Sound > Output > *Find Bluetooth
audio...*; once paired, they are listed in that menu (shell: `bt audio <name>`, `bt audio off`).
The headphones used last reconnect by themselves when Bluetooth comes up, after the connection was lost, or
when you switch them on; choosing the speaker as output ends that. Their buttons play, pause and skip, and
their volume follows the Cardputer's and the other way round, if the headphones support it.
Headphones that support it get AAC sound, the others SBC. If AAC stutters or does not play, turn *AAC sound* off in
Settings > Bluetooth and reconnect. The headphones' microphone works in the Recorder app, in telephone
quality; most headphones stop the music while it is on.

In Settings > Bluetooth, **I** on a device of a list shows its signal (RSSI), audio format and address.

Open the Music app, or in the shell `play /sd/music/01-arpeggio.wav`. Headphones mute the speaker
automatically. Fn + Q/W/E control playback from any app; the display may sleep while music keeps
playing.

* **Formats.** MP3, FLAC, Ogg Vorbis, Opus (`.opus`, up to 8 channels), AAC-LC in `.m4a` / `.m4b` / `.mp4`
  or ADTS `.aac`, ALAC (Apple Lossless) in `.m4a` / `.mp4` / `.caf`, and WAV. Surround files are mixed down to stereo. HE-AAC plays its basic layer
  (half the sample rate, the treble above it missing); AAC Main/LTP and fragmented MP4 are not
  supported.
* **Gapless.** Tracks follow each other without a pause, also when their sample rates differ. The sound of
  other apps is mixed into the music.
* **Playlists.** `.m3u` and `.m3u8` files play from the Music app, the Files app or `play
  list.m3u`. Entries may be relative to the playlist, absolute (`/sd/...`, or `/music/...` and
  `C:\Music\...` as written on a PC) or `file://` URLs. `queue save /sd/music/mix.m3u8` saves the
  current queue as a playlist.
* **Cover art.** The now-playing screen shows the picture embedded in the file (ID3, FLAC, Ogg,
  MP4) or an image in the track's folder (`cover.jpg`, `folder.png`, `front.jpg`, …): JPEG, PNG,
  BMP or GIF.

## Camera and motion sensor

The Cardputer Zero has a camera (Sony IMX219) and a motion sensor: accelerometer and gyroscope (Bosch
BMI270), and on newer boards a compass (Bosch BMM150). The **Cardputer Zero Lite has neither**: the
Camera and Level apps are hidden there, and `camera` / `imu` say "no camera / no IMU on this device".

* **Photos** are uncompressed 24-bit BMP files in `/sd/DCIM` (`IMG_0001.bmp`, …), readable on any
  PC. A full-size photo (1280x960) is 3.5 MiB. `camera snap /sd/x.bmp 640x480` takes one from the shell.
* **Colours look wrong** (a big coloured wall can fool the automatic white balance): set fixed gains,
  e.g. `set camera.wb 1.8,1.4`; `cfg unset camera.wb` goes back to automatic.
* **Compass**: calibrate it once per device (Level > Compass > **Enter**, then turn the Cardputer slowly
  through every direction, also upside down, until the bar is full). Keep it away from magnets,
  speakers and steel, during the calibration too: a laptop or a phone a few centimetres away can turn
  the heading by tens of degrees. To compare with a phone's compass, measure one at a time, the other
  at least 30 cm away. It shows magnetic north; a phone set to true north differs by the local
  declination (about 7° to 9° in Japan).
* **Power**: the camera and the sensors are switched off whenever no app uses them, and also while
  the display sleeps.

## Infrared remote control

The Remote app keeps one file per remote control in `/sd/remotes`.

### Air conditioners

*New remote* > *Air conditioner*, then the maker: Daikin, Mitsubishi Electric, Panasonic, Hitachi, Fujitsu General, Toshiba,
Sharp or Mitsubishi Heavy Industries. Nothing has to be learned.

| Key | |
|---|---|
| Enter | on / off |
| ↑ / ↓ | temperature |
| ← / → | mode: auto, cool, heat, dry, fan only (what the maker has) |
| W | fan: auto, low, medium, high |
| S | send the state again |

While it is on, each change is sent a moment after the last key. Infrared goes one way: the screen shows what was sent last, not
what the air conditioner does. Set the vanes and timers on the original remote control; each signal puts the vanes on automatic
and clears the timers.

There is one code per maker, a common one, and makers use several: if yours does not react, learn its buttons instead.

### Learned remote controls

1. *New remote* > *Learn from a remote control*, and a name (`TV`). The key pad opens: the 28 keys in the middle of the keyboard (4 to 0, E to O,
   D to L, Z to M), a grid of 7 x 4, all of them free.
2. Press the key that shall send the button, and enter a name for it (`Power`).
3. Hold your remote control 5 to 20 cm in front of the Cardputer and press the button briefly. The
   screen shows the signal and what it is: a protocol with address and command, `AEHA` with its length
   (Japanese air conditioners and lights), or `Raw`.
4. **T** sends it as a test, **Enter** keeps it, **R** receives again.

From then on, one press of that key sends the button, and holding it repeats. F, Z, X and C are ordinary keys here. With a
mouse, click the key on the screen.

**Tab** switches to the button list and back. There, the arrows select a button, **Enter** sends it, and:

| Key | |
|---|---|
| N | learn a new button, on the first free key |
| R | learn the selected one again |
| E / D | rename / delete |
| K | give it another key: press the new one. If that key has a button, the two swap |

* **Files without keys** (from elsewhere, or made before the key pad) get them in the order of the file: 4 to 0, E to O, D to L, Z to
  M. The app saves them with the next change, as a comment (`# key: P`). Buttons beyond the 28th are only in the list.

* **Air conditioners** whose maker is not in the list below: their remotes send the whole state (mode, temperature, fan) with
  every key. Set the state you want on the original remote control first, then learn one button for it (`Cool 26`). Such
  long codes are sent once, also when Enter is held.
* **Files** use the text format of the Flipper Zero (`.ir`), so remotes from elsewhere can be copied to
  `/sd/remotes`. NEC, NECext, Samsung32, Kaseikyo (AEHA 48 bit), SIRC (12, 15, 20 bit), RC5, RC5X, RC6 and raw
  signals are sent. Buttons with another protocol are shown grey and stay in the file.
  A remote has at most 200 buttons.
* **"No clear signal"**: hold the remote control closer, away from sunlight and lamps. The receiver only
  sees carriers near 38 kHz; most remote controls use 36 to 40 kHz. It cannot measure the carrier, so raw
  signals are sent at 38 kHz (`frequency:` in the file changes it).
* **Power**: the receiver interrupts only while the learning screen is open.

## HDMI monitor (desktop)

Connect a monitor or TV to the HDMI port. CardputerOS opens a desktop on it: every app runs in its
own window, several at once, and the built-in screen mirrors the window you are typing into. Text
is drawn with smooth fonts at the monitor's resolution (2x at 1080p); the built-in screen keeps its
own pixel font. A USB mouse and a USB keyboard work on the desktop too (see above; the
Windows key opens the Apps menu).

| Action | Keys |
|---|---|
| Apps menu (start an app, full screen, show the desktop, turn the screen off) | **Fn + Esc**; in the menu ↑/↓, a letter jumps, Enter starts, Esc closes |
| Next / previous window | **Alt + Tab** / **Alt + Aa + Tab** |
| Maximise / restore the window | **Alt + Enter** |
| Full screen (no title bar, no task bar) and back | **Alt + Aa + Enter** or **Alt + F11**; also in the Apps menu |
| Larger / smaller window | **Alt + =** / **Alt + -** |
| Minimise | **Alt + M** |
| Close the window (ends the app) | **Alt + Q** (or Alt + F4); Esc in most apps does the same |
| Move the window | **Alt + arrows** or **Alt + F/Z/X/C**; with Aa four times as far |
| Show workspace 1–4 | **Alt + 1** … **Alt + 4** |
| Previous / next workspace | **Ctrl + Alt + ←/→** or **Ctrl + Alt + Z/C**; with Aa the window comes along |
| Send the window to workspace N | **Alt + Aa + N** (you stay where you are) |

Starting an app that is already open brings its window to the front (on its workspace). Unplugging
the cable moves the app you were using back to the built-in screen and closes the others. The
monitor turns off with the built-in screen (`power.sleep_s`) and comes back with any key.

**Terminal and SSH.** A larger window shows more columns and rows, with text of the same size: at 1080p
53 x 19 in a new Terminal window, 160 x 61 maximised, 160 x 67 full screen. Long lines are wrapped again and the
history is kept; an SSH host is told the new size. In a window smaller than a new one the text shrinks. The
built-in screen has room for 53 columns only, so it shows the part around the cursor. To enlarge
the text instead, like the other apps do: `cfg set term.reflow 0`, then open the app again.

**Workspaces.** The desktop has four workspaces, like JWM's desktops: each keeps its own windows,
and the task bar lists the windows of the one shown. The boxes left of the window buttons (the
pager) show each workspace in miniature; click one to go there, turn the mouse wheel over them or
over the bare desktop to step through them, or drag a window's title bar onto one to move the
window there. A new app opens on the workspace you are on. On an empty workspace no app has the
keyboard, and the built-in screen says which workspace you are on. Settings > Display >
*Workspaces* sets how many (1 to 9; 1 turns them off).

**Task bar.** At the right it shows what the built-in screen's status bar shows, in the same order:
Shift / Sym / Fn, unread notifications, music, Bluetooth, wired LAN, WiFi, battery and the clock,
including the WiFi signal in dBm, the battery voltage and the seconds when they are turned on
(Settings > Display > STATUS BAR, `time.seconds`).

**Size (HiDPI).** Settings > Display > HDMI DESKTOP sets how large everything is on the monitor,
and the change shows at once, with the open windows kept:

| Row | What it does |
|---|---|
| Desktop on HDMI | open the desktop when a monitor is connected (off: the monitor stays dark) |
| Scale (HiDPI) | Auto (2x at 1080p), 1x, 1.25x, 1.5x, 1.75x, 2x, 2.5x, 3x or 4x; Enter opens a list with the desktop size of each (1080p: 1x 1920x1080, 1.25x 1536x864, 1.5x 1280x720, 1.75x 1097x617, 2x 960x540, 2.5x 768x432, 3x 640x360, 4x 480x270) |
| Desktop size | the desktop's size in points at this scale |
| Half resolution | draw at half the resolution and let the display hardware enlarge it: less work, softer text (2x and 4x only) |
| Mirror window on LCD | show the window you are using on the built-in screen too |
| Workspaces | how many workspaces the desktop has: 1 (none) to 9, 4 by default |

A fractional scale (1.25x, 1.5x, ...) draws everything at the next whole scale and shrinks it to
the monitor, so text stays sharp; it uses more memory and a little more work for each change on the
screen (nothing while the screen is still). Other values work too: `cfg set wm.scale 1.6`, then
`wm restart`.

The wallpaper follows the accent colour (Settings > Display > Accent colour); the high-contrast
theme has a plain black one. Settings: `wm.*` and `font.*` above (`wm restart` in the shell
applies them at once); `config.txt` on the card can force a mode, e.g. `hdmi_group=1` +
`hdmi_mode=4` for 1280x720. Shell: `wm` lists the windows (`wm stats`: how long the last pictures
took to draw),
`hdmi` shows the monitor and mode, `font` the fonts.

## Battery tips

* Keep WiFi and Bluetooth off when not needed (they are the biggest consumers after the display).
* Lower `display.brightness` and `power.sleep_s`.
* The CPU runs at 600 MHz when idle and sleeps between events; there is no background polling.
* An HDMI monitor keeps the HDMI output and the memory bus busy while it shows a picture: unplug it
  when you do not need it (the output is off without a cable), or use `wm.lowres=1`.
