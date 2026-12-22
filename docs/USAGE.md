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
| Back to the launcher (HOME) | **Fn + Esc** |
| Play-pause / previous / next track | Fn + Q / Fn + W / Fn + E |
| Mute / volume − / volume + | Fn + A / Fn + S / Fn + D |
| Brightness − / + | Fn + U / Fn + I |
| Symbols `! @ # …` | Sym + 1 … 0, Sym + letters (see input.md) |
| Ctrl / Alt shortcuts | hold Ctrl / Alt like on a PC (Ctrl + C interrupts a command) |

Holding a key repeats it after 0.4 s (settings `input.repeat_delay_ms`, `input.repeat_rate_ms`).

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
| **Settings** | Display (brightness, status bar: WiFi dBm, battery voltage), WiFi (scan, connect, forget), Bluetooth (on/off, scan, pair), Sound (volume), Keyboard (repeat delay/rate), Terminal (cursor), SSH server (on/off, password, keys), Power & battery (dim/sleep timers), Date & time (time zone, 24 h, show seconds), About |
| **System** | CPU load and clock, temperature, memory, battery voltage, uptime and a live thread list (`S` changes the sort order) |
| **Files** | Browse the SD card; Enter opens a folder, plays audio files or shows text files (H = hex view). A selected name too long for the row scrolls. Ctrl+C / X / V copy, cut, paste; Ctrl+R rename; Ctrl+N new folder; Ctrl+D or Delete deletes; Ctrl+H shows hidden files |
| **Music** | Plays MP3, FLAC and WAV from `/sd/music` (sub-folders included): track list, *Play all*, now-playing screen with progress, spectrum, shuffle and repeat. Playback continues while the display is off and in other apps (Fn + Q/W/E control it anywhere) |
| **Terminal** | The command shell (below) in a VT100 terminal; Fn + K is a normal key here, use Fn + Esc for HOME |
| **Python** | Python 3 REPL (MicroPython) on the screen; files on `/sd`, `os.system()` for shell commands. Ctrl+D or `exit()` returns to the launcher; Fn + Esc also stops a running program — see [Python](#python) |
| **SSH** | SSH client: *New connection* (`user@host:port`) and up to 16 saved hosts (Connect / Edit / Delete; passwords are never saved), password or key login (create a key with `ssh-keygen` in the shell) |
| **USB** | *Connect to PC*: the SD card becomes the USB drive `CARDPUTER` on a PC (USB switch on Slave, right USB-C port); software updates (*Install update*, *Previous version*), running version / build / slot — see [Updates over USB](#updates-over-usb) |

The **power button**: short press turns the display off/on (music keeps playing), hold it for 1.5 s
for the power-off / reboot dialog.

### User apps

Apps that are not part of the OS are files in `apps/` on the SD card, for example `bambuddy.app` and
`v3dbench.app`. To install one, use any of these; no OS update or restart is needed:

* copy the `.app` file into `apps/` (USB drive or card reader) and go back to the launcher;
* from a computer with the USB console: `python3 tools/czterm.py install my.app`;
* in the shell: `app install /sd/my.app`.

`app list` shows the installed apps and their versions, `app info ID` the details, and `app remove ID`
deletes one (or delete the file). An OS update leaves the apps alone. If an app says that it needs
another CardputerOS version, install a newer build of the app or of the OS. Apps have full control of the
device: install only those you trust. Writing one: [modules/appmod.md](modules/appmod.md).

## Shell (serial console, Terminal app, SSH)

The same command shell is available on the serial console (115200 8N1 on GPIO14/15, or the QEMU
console), in the Terminal app and over SSH. `help` lists all commands, `help <cmd>` explains one.
Line editing: Tab completes, Up/Down history, Ctrl+A/E/K/U/W/L, Ctrl+C interrupts.

Most useful commands (all of them: `help`):

| Area | Commands |
|---|---|
| Files | `ls [-l]`, `cd`, `pwd`, `cat`, `head`, `tail`, `cp [-r]`, `mv`, `rm [-r]`, `mkdir [-p]`, `rmdir`, `touch`, `stat`, `df`, `hexdump`, `edit FILE` (full-screen editor, ^S save, ^Q quit) |
| Music | `play [file\|dir]`, `pause`, `stop`, `next`, `prev`, `np`, `queue`, `seek`, `shuffle`, `repeat`, `music` (open the app), `audio vol 0-100` |
| WiFi | `wifi on\|off`, `wifi scan`, `wifi connect <ssid> [password]`, `wifi status`, `wifi list`, `wifi forget`, `ifconfig`, `ping [-c n] host`, `nslookup`, `ntp`, `netstat`, `http url` |
| Bluetooth | `bt on\|off`, `bt scan [seconds]`, `bt devices`, `bt pair\|connect\|disconnect <dev>`, `bt name`, `bt discoverable` |
| SSH | `ssh [-p port] [user@]host [cmd]` (client, `~.` quits), `sshd start\|stop\|status`, `ssh-keygen` |
| Settings | `set KEY VALUE`, `get KEY`, `cfg list` / `cfg get` / `cfg set` / `cfg unset` |
| USB & updates | `usb` / `usb drive` (SD card as a USB drive, Ctrl+C stops) / `usb stop`, `update status`, `update check`, `update apply [FILE]`, `update rollback` |
| USB host, wired LAN | `lsusb [-v]`, `usbhost` (status) / `usbhost check` / `usbhost start` / `usbhost stop`, `ifconfig` (`eth0`) |
| System | `version`, `uname -a`, `uptime`, `free`, `ps` (`ps -p`: processes), `top`, `dmesg`, `hwinfo`, `vchiq [status|init|peek|open FOURCC]` (VideoCore channel), `mmal [version|probe|try NAME|pair A B FLAGS|post NAME DIR IDX|act NAME DIR IDX VERB|dbgact|dbgtun|svc HEX|req VER MIN|status|close]` (MMAL control plane over VCHIQ - the isp is not registered in the current firmware build and GPU tunnels are not answered there, so `probe` reports exactly what happened and exits non-zero until they work), `sdinfo`, `battery`, `power`, `date`, `lcd`, `kbd`, `app list` / `app <id>`, `reboot`, `poweroff` |
| Background jobs | `cmd &` (runs in the background, prints `[N] PID`), `jobs`, `kill [-INT\|-TERM\|-KILL] PID\|%N`, `wait [PID\|%N]`, `logs PID\|%N` (the job's output, last 16 KiB) |
| Apps | `app list`, `app <id>`, `app home`, `app install FILE`, `app remove ID`, `app info ID`, `app rescan` |
| Scripting | `sh FILE` / `sh -c '...'`, `source`, `echo`, `env`, `export`, `sleep`, `true`, `false`, `history`, `python [FILE \| -c CODE \| -m MOD]` |

Syntax: `cmd; cmd && cmd || cmd`, `cmd &`, `> file`, `>> file`, `NAME=value`, `$NAME`, `$?`, quotes,
`\` escapes and `#` comments.

A background job has no input, keeps its output for `logs`, and keeps running after the SSH
session or terminal that started it closes. It runs at low priority: it gets the CPU when the
foreground app is idle.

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

Settings are stored in `/sd/system/settings.ini` on the SD card (also editable on a PC) and changed
in the Settings app or with `set KEY VALUE` / `get KEY` in the shell.

| key | default | meaning |
|---|---|---|
| `display.brightness` | 60 | backlight 0–100 |
| `power.dim_s` | 20 | seconds without input before the display dims |
| `power.sleep_s` | 60 | seconds before the display turns off (any key wakes it) |
| `audio.volume` | 50 | speaker / headphone volume 0–100 |
| `wifi.enabled` | 1 | WiFi radio on at boot (powers down after 120 s idle without a saved network) |
| `wifi.autoconnect` | 1 | join known networks automatically |
| `bt.enabled` | 0 | Bluetooth radio on at boot |
| `bt.name` | Cardputer | Bluetooth device name |
| `ssh.enabled` | 1 | SSH server on port 22 |
| `ssh.password` | cardputer | SSH password — **change it** |
| `time.tz_offset_min` + `time.tz_min` | 540 | time zone, minutes east of UTC (540 = JST); set both (the Settings app does) |
| `time.24h` | 1 | 24-hour clock |
| `time.seconds` | 0 | show seconds in the home-screen clock and the status bar (Settings > Date & time > *Show seconds*) |
| `ui.status_rssi` | 0 | show the WiFi signal in dBm next to the bars in the status bar (Settings > Display > *WiFi signal in dBm*) |
| `ui.status_volts` | 0 | show the battery voltage next to the percentage in the status bar (Settings > Display > *Battery voltage*) |
| `usb.console` | 0 | USB serial console for a PC on at boot (USB switch on Slave, right USB-C port) |
| `usb.host` | 1 | USB host mode (wired LAN, USB-A) when the USB switch is on Host at boot |
| `mmal.fourcc` | unset | hex VCHIQ service name for the MMAL client; leave it unset for the standard lowercase `'mmal'`. Set it only if a firmware build registers a differently-named MMAL service |
| `mmal.version` / `mmal.min_version` | unset | ask for another MMAL protocol revision on OPEN (diagnostics; measured here: versions 15, 14 and 12 all answer the same way). Leave them unset unless investigating a firmware variant |
| `tailscale.enabled` | 0 | start the Tailscale client at boot; with 0 nothing runs at all - no thread, no socket, **zero idle wakeups/s** |
| `tailscale.authkey` | (empty) | authentication key for the tailnet. Its value is never printed or logged; `tailscale status` shows only `<set>` or `<empty>` |
| `tailscale.hostname` | cardputer-zero | name this device advertises inside the tailnet |
| `tailscale.derp_region` | 20 | preferred DERP relay region: 20 = Tokyo, 14 = US East, 6 = Europe |

## WiFi

WiFi is on by default; without a saved network nearby the radio powers itself down after 120 s
idle (battery). Pick a network in Settings → WiFi and enter the password, or use the shell:

```
wifi on
wifi scan
wifi connect "MyNetwork" "secret"
ifconfig
```

## Wired LAN (USB host mode)

The Cardputer Zero's RJ45 port is a USB Ethernet chip on the internal USB hub. The hub's other ports
are the USB-A port, the left USB-C port and the HAT connector.

1. Set the **USB switch to Host** (the green light comes on) and plug in the LAN cable. The switch
   is read at power-on. With the USB serial console on (`usb.console=1`), a later move is noticed
   by itself; otherwise run `usbhost check` in the Terminal app (or restart).
2. The adapter appears as `eth0` and gets an address by DHCP: `ifconfig`. It takes about 8 seconds
   after the switch moves (most of it is the cable negotiating). A wired connection is preferred
   over WiFi for outgoing traffic. The home screen shows *Wired LAN* (or *Wired*) and its address,
   and the status bar a small network icon. SSH works over it like over WiFi.
3. `lsusb` lists what is on the hub, and `usbhost` shows the state (link, speed, frames, errors).

With the switch on Host the right USB-C port is not connected: no USB drive, no USB serial console.
Moving the switch back to Slave stops host mode and brings the console back if it was on. With the
console on, a computer that goes to sleep sees the Cardputer disconnect and reconnect once: the
Cardputer checks whether the switch moved to Host. Other
USB Ethernet adapters of the CDC ECM kind work on the USB-A port as well. Keyboards, mice and other
full/low-speed devices are listed but not supported yet. While host mode runs, the hub and the LAN
chip are powered: set the switch to Slave when you do not need them, to save battery.

## SSH

With WiFi or wired LAN connected, log in from a computer:

```sh
ssh cardputer@<ip-address>          # password = ssh.password (default "cardputer")
```

For key login copy your public key to `system/ssh/authorized_keys` on the SD card (one key per line).
The host key is generated on first start (`system/ssh/ssh_host_ed25519_key`). In the emulator the
guest's port 22 is forwarded to `127.0.0.1:2222`.

## Tailscale

`tailscale status` prints the state (`disabled`, `disconnected`, `connecting`, `connected`), the
address in the tailnet if there is one, the peer count and the hostname. It never prints the auth
key - it shows `authkey=<set>` or `authkey=<empty>`. `tailscale up` starts an attempt for this boot,
`tailscale down` stops it, `tailscale peers` lists known peers and `tailscale ping <name>` measures a
round trip to one of them. The transport is the vendored WireGuard + Noise code in
`third_party/microlink`; docs/modules/tailscale.md states which stages are proven and which are not yet
verified against a real tailnet.

## Music

Copy `.mp3`, `.flac` or `.wav` files into `music/` on the SD card. Open the Music app, or in the shell
`play /sd/music/01-arpeggio.wav`. Headphones mute the speaker automatically. Fn + Q/W/E control
playback from any app; the display may sleep while music keeps playing.

## Video

H.264 (Annex-B, `.h264`) decodes on the VideoCore and the picture is converted
on the CPU.  In the shell:

```sh
h264 bench /sd/test_320x176.h264   # decode-only timing: frames, us/frame, fps
h264 play  /sd/clip.h264           # decode and show each frame on the panel
h264 info  /sd/clip.h264           # NAL census and access-unit split, no decode
```

There is no audio path for H.264 yet; use Music for MP3/FLAC/WAV.  The panel
letterboxes or crops to fill 320x170.

## Messages to resident programs

A program that keeps running in the background can answer other programs by name:

```sh
port demo &              # a small example service called "demo"
port call demo hello     # ask it something and print the answer (HELLO)
port watch demo &        # print its state whenever it changes; `logs %2` shows it
port                     # all services that can be called
kill %1                  # ends the service; the watcher ends too
```

## Heavy CPU workloads

`heavy` runs five CPU workloads, checks their results, and prints the time on one core and the best
that 2-4 cores could reach. `-j` then runs them on several cores and prints the real speed-up:

```sh
heavy                    # all five, a few seconds
heavy mandel             # one of mandel, hash, mem, wave, compile
heavy -j 4               # the same, then again on 4 cores
heavy -s 4 hash          # 4 times the work (1-8)
heavy -t 60 mandel &     # keep the CPU busy for 60 s in the background; `kill %1` stops it
heavy -q -t 60 hash &    # quietly in the background: cores 1-3 only, core 0 stays free
cores                    # what each CPU core has done; cores 1-3 are off until first used
poolpower > /sd/pp.txt &  # then unplug USB: battery current of idle, quiet and full-speed work (7 min)
```

## Hardware 3D (V3D)

The VideoCore IV's V3D engine renders triangles directly (12 QPUs, tile binning, a hardware
24-bit Z-buffer).  Commands:

```sh
v3d info                 # chip identification: version, slices, QPUs, TMUs, VPM size
v3d tri                  # one Gouraud triangle rendered by the GPU; prints pixel count and time
v3d gltest              # a lit rotating cube through the TinyGL front end (OpenGL-style calls)
v3d dump                # registers, tile memory and the control-list bytes (for bring-up)
v3dbench run            # the 5-scene benchmark (from the user app "V3D 3D Bench", as all v3dbench commands)
v3dbench scene 5 40     # one frame of scene 5 at angle 40 on the screen
v3dbench heavy 8 2 6 8  # scene 6 load: spheres, samples/pixel, bounces, fog steps
v3d perf on               # count V3D cycles, stalls and cache misses; draw, then `v3d perf`
v3dbench stress 15000 30  # n lit particles (size/1000): CPU, bin and render time per frame
v3dbench path cpu         # TinyGL's vertex work on the CPU (qpu, the default: on the QPUs)
v3d dmaloop 10            # 10 s of a spinning cube drawn and sent to the LCD by DMA alone
v3d panelcheck            # the V3D writing the LCD's byte order, checked against plain RGB565
```

`v3d tri` also takes bring-up options (`ms`, `noz`, `min`, `sem`, `dfs`, `fl=<hex>`); normal use
needs none of them.  The output is blitted to the panel.

## Battery tips

* Keep WiFi and Bluetooth off when not needed (they are the biggest consumers after the display).
* Lower `display.brightness` and `power.sleep_s`.
* The CPU runs at 600 MHz when idle and sleeps between events; there is no background polling.
