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

## Shared SKK input

With [CZ_IME_SKK](modules/apps.md#shared-skk-input-optional-qemu), Terminal,
SSH Client and ordinary text dialogs start in ASCII. Press Ctrl+Space or Henkan
to switch modes. To keep Ctrl+Space available to a terminal program, run
`cfg set ime.alt_j 1` to use Alt+J instead. Set it to 0 to restore Ctrl+Space.
Ctrl+J still passes through in the terminal. In a zcode document use Ctrl+J.

Type `Nihongo` with an uppercase N and press Space to look up 日本語.
Space advances, `x` goes back, and Enter commits the candidate. Press Enter
again to submit the command. Esc returns to the reading and a second Esc
cancels it. Lowercase romaji commits kana directly. With no pending text,
`q` switches between hiragana and katakana and `l` returns to ASCII.
The upper-right overlay shows the mode and pending text locally.

Password dialogs and the local shell's no-echo prompt bypass conversion.
**Switch to ASCII before entering secrets in a remote shell.** The SSH client
cannot tell when a remote program disables echo, so pending text could appear
in the overlay.

## zcode (optional emulator build)

Start **zcode** in the launcher or type `app zcode` in the emulator console.
It opens `/sd/zcode.md` on the virtual card, or a Japanese sample if the file is absent.
The editor accepts UTF-8 files up to 1 MiB, preserving an optional BOM and either
LF or CRLF line endings. It refuses mixed line endings. The active line shows the
Markdown punctuation. Other lines show a live preview of headings, checklists,
quotes, emphasis, links and fenced code. Long lines wrap. Lines over 4096 bytes
show a moving window of source text around the cursor. The full line remains
editable. The size limit includes the BOM and on-disk line endings. Undo groups
consecutive typing, Backspace and Delete separately. Moving the cursor or saving
ends a group. Undo retains at most 32 groups with a 4 MiB estimated budget.
Undoing back to the saved version clears the modified indicator.

| Keys | Action |
|---|---|
| Ctrl+N | Start an empty document |
| Ctrl+O | Browse the virtual SD for folders, Markdown and TypeScript files. Choose `../` to go up |
| Ctrl+F / Ctrl+G | Find literal text / find the next match, using the current selection if present |
| Ctrl+Shift+V | Switch preview and source |
| Ctrl+Enter | Toggle the task on the current line |
| Shift+arrows, Ctrl+A | Select text, select all |
| Ctrl+X/C/V | Cut, copy, paste within the editor |
| Alt+B/I | Surround the selection with bold or italic markers |
| Ctrl+Z/Y | Undo or redo, up to 32 groups |
| Ctrl+S / Ctrl+Shift+S | Save / save under a new name |
| Esc | Open the zcode menu. Choose Close editor to exit and confirm discarding unsaved changes |
| HOME | Keep an unsaved draft in RAM until the next launch in this boot |

Ctrl+S captures the current version and saves it in the background. You can
keep typing. Later edits stay marked as modified. Press Ctrl+S again to queue
the latest version. Only the last queued request is kept. A write failure
stops the queue. Check the error and save again. HOME allows the writer to
finish and keeps the draft in RAM. Wait for completion before opening another
document, using Save As again, closing the editor, or shutting down.

Open **Esc → Settings** to see the editor font. With the optional font pack,
use Up/Down to compare **Smooth** (default) and **Bitmap** (AA off, one screen
pixel per font dot). Enter applies and saves the choice for zcode. Esc cancels.
Bitmap uses 6×8 Latin and 12×13 Japanese glyphs, so line breaks can change.

Names are relative to `/sd`.
For example, enter `notes/todo` to create `/sd/notes/todo.md` in an existing
folder. Save As refuses existing names. The picker lists up to 512 matching
items per folder. Saving stops if the document changed on disk. After an
interrupted save, inspect the original and its `.tmp` and `.bak` siblings on a
copy of the card. The editor leaves them alone until the conflict is resolved.

### Japanese input in the document

Press Ctrl+J for hiragana. Type lowercase romaji, use Q (unshifted) to toggle
katakana, and L (unshifted) to return to ASCII. For kanji, start the reading
with a capital letter, e.g. `Nihongo`, then press Space. Space advances through
candidates, X (unshifted) goes back, and Enter commits the candidate. Esc
returns to the reading, then cancels it. The bottom strip shows pending text.
Conversion requires [a local dictionary](modules/apps.md#zcode-optional-qemu)
on the virtual card. Without it, Enter commits the reading as kana. This
version supports readings without okurigana and does not learn new words.

## JavaScript on SD

With [CZ_NODE and its SD files](modules/apps.md#javascript-on-sd), run
`node /sd/main.js arg` or `node -e 'console.log(6*7)'` in the shell. Ctrl+C
interrupts the running program. To test a smaller budget, use
`node --memory-limit-mib=32 /sd/main.js`. Use trusted scripts only.

This early Node.js subset supports ES modules, relative SD imports, top-level
await, console output, process arguments, microtasks, timers and
`import {setTimeout as sleep} from "node:timers/promises"`.

Use `node:net` for IPv4 TCP and `node:dns/promises` for a single IPv4 lookup.
This example listens only on loopback. Choose an explicit local IPv4 address
to accept LAN connections. The default is 127.0.0.1.

```js
import {createServer} from "node:net";
const server = createServer(socket => {
    socket.on("data", bytes => {
        if (!socket.write(bytes)) socket.pause();
    });
    socket.on("drain", () => socket.resume());
    socket.on("error", e => console.error(e.code));
});
server.listen(8080, "127.0.0.1", () => console.log("Ready"));
```

Data events deliver Uint8Array chunks. Use `setEncoding("utf8")` to receive
text across segment boundaries. Keep each write buffer intact until the
write callback. CommonJS, packages and UDP bindings
are still pending.

### Fetch and files

For a bounded-memory HTTP or HTTPS download, pass the unread response
body directly to `writeFile`. Check the status first. A 404 also has a body.

```js
import {writeFile} from "node:fs/promises";
const response = await fetch(process.argv[2], {signal: AbortSignal.timeout(60000)});
if (!response.ok) {
    await response.body.cancel();
    throw Error("HTTP " + response.status);
}
await writeFile("/sd/download.bin", response.body);
```

Fetch resolves at headers. An abort, a short Content-Length body or an
unfinished chunked message rejects the body read. A close-delimited response
has no declared size to check. Use a trusted digest or application-level
validation when completeness matters. Consume or cancel every body.
Leaving a large response unread pauses the socket and can keep the VM alive.
For manual processing use `for await (const bytes of response.body)` or
`response.body.getReader()`. These are single-use byte streams. The convenience
readers `text()`, `json()` and `arrayBuffer()` still buffer the entire body.
Request streaming and automatic decompression are unavailable. Redirects
default to follow (20 hops, no HTTPS downgrade). Manual and error modes
are available. Aborting cannot undo work already performed by a server.

`node:fs/promises` and `node:fs`'s `promises` support readFile (Uint8Array or
UTF-8), writeFile, appendFile, stat, readdir, mkdir (including recursive),
access (existence), rename, unlink, rm (files) and rmdir (empty directories).
Relative paths use the shell working directory. Writes and appends publish
a complete replacement after sync and close. Leave space for the entire new
file. Appending copies the old content. Streaming saves release the VFS lock
between writes. Concurrent successful replacements use the last published
version. Ordinary writes and appends keep the lock throughout.
Cancellation before publication discards the staged version. Completed writes
remain committed. There is no multi-file transaction, power-loss protection,
user isolation, or private storage. See [storage](modules/storage.md).

### HTTP, HTTPS and TLS

`node:http` and `node:https` expose `get`, `request` and `createServer`.
They handle one HTTP/1.x exchange per connection, with Content-Length or
chunked bodies. Incoming headers are limited to 16 KiB. There is no connection
pool, automatic redirect handling, HTTP/2 or WebSocket upgrade.

```js
import https from "node:https";
https.get("https://localhost:8443/status", res => {
    console.log(res.statusCode);
    res.setEncoding("utf8");
    res.on("data", text => console.log(text));
}).on("error", err => console.error(err.code));
```

`node:tls` provides `connect` and `createServer` using TLS 1.2. Set the clock
before connecting. Clients require a trusted chain, matching hostname and valid
dates. To connect by IP to a named service, set `servername` to the intended DNS
name. A per-connection `ca` PEM string replaces the default roots.

Keep these files under `/sd/tools/node/` on a trusted SD card.

| File | Use |
|---|---|
| `ca.pem` | Client roots. See [preparation](modules/apps.md#preparing-tls-files). |
| `ca.crl` | Optional PEM certificate revocation list for the relevant issuer. |
| `server.pem` | Server certificate followed by intermediates. |
| `server.key` | Matching unencrypted PEM private key. Keep it private. |

Pass `{}` to `https.createServer({}, handler)` or `tls.createServer({}, handler)`
to use SD credentials. Passing both `cert` and `key` as PEM strings fixes the
credentials for that server instance. Each file is limited to 1 MiB.

Stage replacement files under temporary names and verify their provenance
before renaming them into place. New handshakes read the current files, even
when file sizes and timestamps match. A missing or invalid CA bundle fails
the default client handshake. A mismatched key pair fails server setup, so
pause new accepts during a key change if interruptions matter. Existing
connections retain the credentials already negotiated. Close them explicitly
when distrust must take effect immediately.

Update the issuer's CRL separately when a leaf certificate is revoked.
There is no automatic CRL download or OCSP. Without a matching CRL, chain,
name and date checks alone do not establish revocation status.

## TypeScript

Open a `.ts`, `.tsx` or `.jsx` file in zcode or save a new document with an explicit
extension. The editor shows numbered source lines and basic line-local syntax
colors. Editing works without the [compiler tools](modules/apps.md#typescript-on-sd).

With `CZ_TYPESCRIPT` and the SD tools installed, press Ctrl+Enter to check the
current buffer, including unsaved edits. A red wavy underline marks the selected
error range, with a red marker in the margin. The panel shows the TS code, one-based line and UTF-16 column, and
up to two lines of explanation. Changing the document invalidates the result.

| Key | TypeScript editor |
|---|---|
| Ctrl+H | Show type and documentation at the cursor |
| Ctrl+D | Go to definition |
| Ctrl+R | List references |
| Ctrl+T | Search symbols by name in the current folder |
| Ctrl+Space | Request completions. Typing a dot also requests member completions |
| Up / Down, Enter, Esc | Select a result, accept or dismiss |
| Ctrl+E | Jump to the selected diagnostic |
| F8 / Shift+F8 | Next / previous diagnostic, wrapping around |

The first query loads TypeScript from the SD card. Continue editing while it
loads. Only results for the matching document version and query position are
shown. Save before jumping to another file. The editor can see a bounded set
of neighboring TypeScript and JSX files. The shell compiler handles a single file.

For JSX, try saving the following as `App.tsx`. Use Ctrl+Enter to check
component properties or `tsc App.tsx App.js` in the shell to produce JavaScript.

```tsx
export default function App() {
  return <Column gap={4}>
    <Text>Hello!</Text>
    <Button onPress={redraw}>Go</Button>
  </Column>;
}
```

The output calls `UI.createElement`. The compiler does not execute the code.
The GUI runtime and live preview are planned.

In the shell, use
`tsc demo.ts` to check a saved file or `tsc demo.ts demo.js` to create a new JS
file. Existing output files are protected. These are the supported arguments
of the CardputerOS command.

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
| System | `version`, `uname -a`, `uptime`, `free`, `ps`, `top`, `dmesg`, `hwinfo`, `vchiq [status|init|peek|open FOURCC]` (VideoCore channel), `mmal [version|probe|try NAME|pair A B FLAGS|post NAME DIR IDX|act NAME DIR IDX VERB|dbgact|dbgtun|svc HEX|req VER MIN|status|close]` (MMAL control plane over VCHIQ - the isp is not registered in the current firmware build and GPU tunnels are not answered there, so `probe` reports exactly what happened and exits non-zero until they work), `sdinfo`, `battery`, `power`, `date`, `lcd`, `kbd`, `app list` / `app <id>`, `reboot`, `poweroff` |
| Scripting | `sh FILE` / `sh -c '...'`, `source`, `echo`, `env`, `export`, `sleep`, `true`, `false`, `history`, `python [FILE \| -c CODE \| -m MOD]` |

Syntax: `cmd; cmd && cmd || cmd`, `> file`, `>> file`, `NAME=value`, `$NAME`, `$?`, quotes,
`\` escapes and `#` comments.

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

## Battery tips

* Keep WiFi and Bluetooth off when not needed (they are the biggest consumers after the display).
* Lower `display.brightness` and `power.sleep_s`.
* The CPU runs at 600 MHz when idle and sleeps between events; there is no background polling.
