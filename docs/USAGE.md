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

The [ZClaw build](../examples/zclaw/README.md) starts with a Japanese app list and Sora.
A long message from Sora scrolls by itself; **Fn+L** / **Fn+M** (Page Up / Page Down) scroll it by hand.
Use **Tab** to switch between Home and chat. **Ctrl+J** starts SKK. Type
`Nihongo`, press Space for candidates, Enter to accept 日本語, then Enter to send.
Tab leaves the request running. The latest reply appears on Home. In chat, use **Up / Down** (Fn+F / Fn+X) to scroll longer answers.
Left / Right navigates approval details. Type `?` for help. Press **y** or **n** once
at a confirmation prompt. Enter never confirms a permission request.
Settings → H changes the layout, ZClaw access, reply visibility and motion.
In Settings → Home, choose スキン to change the companion on Home and
in chat. Left/right steps through the list, Enter opens all seven choices.
This keeps the same agent, permissions and conversation.
On Home, the fox winks and beckons on returning to idle. Its paws tap
the terminal alternately while thinking and editing. The jellyfish
pulses and trails six tentacles, with moving highlights in its violet eyes.
The rabbit teacher adjusts her glasses while thinking and taps
the terminal while editing. Another skin shows a smiling wireframe cat. Its eyes open and the forehead
jewel lights up while thinking. Its whiskers tap the terminal while editing.
The terminal under Sora automatically follows the two latest tool summaries
in the current request.
A red ! indicates failure. Hiding replies also hides these summaries.
Use Ctrl+H for the full history.
**推論サーバー** on the same page lists the servers Sora can use, and a check marks the one in use. **サーバーを追加** offers OpenAI,
Anthropic, Google Gemini and OpenRouter, which need only a key and a model picked from their list, and any number of others by
their address (`192.168.0.10:8080` is enough). Enter on a server opens its page: use it, change the model, try the connection, delete it.
The chat goes on when you change the server, which then gets all of it once; `/clear` in the chat starts a new one.
OpenAI, Anthropic and Gemini can keep the conversation for a while (you are asked), so the device sends only what is new.
Keys are stored unencrypted on the SD card and are masked while you type (Tab shows them), so use ones with few rights and a
spending limit. HTTPS servers are checked against the certificates in `/sd/system/certs`, which the card has. Details: [examples/zclaw/README.md](../examples/zclaw/README.md).
The dictionary is spelled `/sd/zcode.skk`.

**ZClawの読み上げ** on that page or under Sound (off at first) reads replies aloud with the voice `mio` or `yamato`, in the chat and on
Home; choosing one plays a sample. It needs the speech models on the card (see `say` under the shell commands). **Esc** in the chat or on
Home first stops the voice, then gives up a request she is still working on (it asks first while she develops), and only
with neither leaves the chat. Tab still leaves a request running. Sending the next message also silences the last reply.

In zcode, save and press **Ctrl+L** to open Sora with the current file path.
Use **Ctrl+W** to choose a czgit worktree, or clear the field to leave it.
**Shift+Tab** cycles through 読取専用 (read-only), 毎回承認 (approve each
tool call), and すべて許可 (allow all tools for this request). Read-only
allows the model to see source and diffs but prevents edits and test runs.
Approval prompts use y to proceed and n to stop the remaining work.
The next request defaults to read-only.
In kernels with the [Web](#web) app Sora can read public web pages for a request, in every mode. Sites that the request does not name
are asked about each time, also with すべて許可, because an address tells its site something.
In chat or Home, **Ctrl+O** opens the linked file and **Ctrl+K** shows its czgit
actions. With no linked file these keys open the corresponding app.
**Enter** with nothing typed plays the TinyGL sketch Sora has just finished, moving and full screen; Esc returns. **F5** (Fn+5) does the same, on Home too.

The classic launcher shows one tile per app. Move with the arrow keys, open with **Enter**,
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
your files, the microphone, the camera, the clipboard and the 3D graphics chip it needs your permission. It asks at its first
start (**No** is preselected; with No it starts without them), and Settings > *App permissions* changes the
answer later, from the app's next start. Even with permission for your files, an app never gets to
`/sd/system` (passwords, keys), other apps or their data, and cannot change what the device boots from, nor
write scripts, updates or apps outside its folder. An app can still draw what it likes in its window: do not
type passwords into an app you do not trust.

Apps must be built for the app version this system has (apps made before permissions need a rebuild) and for
functions it knows; otherwise starting one shows a message, and `elf` lists the error. Shell: `elf perms [ID]`
shows permissions, `elf allow ID all|none|ask|PERMISSION...` sets them (`net`, `files-read`, `files`, `mic`,
`camera`, `clipboard`, `gpu`; `ask`: ask again at the next start), `elf reset ID` forgets an app's permissions and settings. `elf` lists the
apps and refused files, `elf info FILE` checks a file without running it, `elf scan` reads the folder
again, `elf run ID|FILE` starts an app (a copy that is running is quit first, so a file just replaced
starts anew), `app quit ID` ends a running app.

Apps published with a release are installed from the internet: Settings > *Software update* >
*Check for updates* lists them (*Get*, *Installed*, *Update*), or `pkg` in the shell (`pkg install
ID`, `pkg remove ID`, `pkg upgrade`); see [Online updates and apps](#online-updates-and-apps).

Writing apps: the SDK (`cardputeros-<ver>-<date>-sdk.zip` next to each release, or `make sdk`) has
the headers, make rules, a template and the example; `make run` in an app's project copies it to the
device over the USB console or SSH and starts it. Its guide: [sdk/README.md](../sdk/README.md).

### Bambuddy

A dashboard for 3D printers behind a Bambuddy server: progress, temperatures, AMS, the camera, the print history and a 3D
view of the G-code. An app from the card that asks for the network. Set the server once in the shell:

```sh
cfg set app.bambuddy/url http://HOST:PORT
cfg set app.bambuddy/api_key KEY        # or app.bambuddy/token TOKEN
cfg set app.bambuddy/poll_s 5           # seconds between requests
```

Settings of the older version (`bambuddy.url` and so on) are not taken over: set them again under these names and
remove the old ones (`cfg unset`). For a server in a tailnet, connect first with `tailscale up`.

### CHIMERA

A voice that is not recorded but simulated: air from the lungs, vocal folds, throat, tongue, lips and nose. An app from the
card; it needs no permission. The left half shows the head cut open while it sounds (blue: body, green: tongue, red: jaw, pink:
lips, white: soft palate; amber: sound pressure and air). **Tab** changes the screen, **/** lists its keys:

| Screen | Keys |
|---|---|
| PLAY | **A**..**L** white keys and **W E T Y U O** black keys sing while held; **Z X** octave, **0**-**9** vowels, Fn + arrows between the vowels, **Q** whisper, **R** creak, **C** vibrato, **-** **=** breath, **M** words to sing (**I**: in romaji) |
| SPEAK | Enter speaks the line, Up/Down choose one, **T** own English text, **J** Japanese typed in romaji, Left/Right pitch, **-** **=** speed |
| SING | Enter sings, Up/Down choose the song, **T** / **J** own words to its melody |
| BEAT | Enter plays, Up/Down choose the beat, Left/Right tempo, **0**-**9** single sounds |
| all | **N** man, woman, child, or the voice of `voice.txt`; **V** the picture at the right (vocal folds, spectrum, spectrogram, tube, vowel map); **B** whole head or mouth and throat; Esc leaves |

It reads English and Japanese: kana, and kanji too when the reading model `chibi-yomi-int4.gguf` (7 MB, with `words.tsv` for English words) or the dictionary
`ja.dic` (39 MB) is on the card (a card you build yourself has the model, the published ones do not; [where they come from](modules/chimera.md#speaking-japanese-without-a-pc)). To correct a reading, write it in katakana
with its accents: `ワタシノ/コ'エ`. **J** in SPEAK opens the dialog with [SKK](#shared-skk-input) already in hiragana where the
kernel has it (kanji: begin with a capital, Space); elsewhere the romaji become kana after Enter. Optional files in `/sd/apps/data/chimera`: `phrases.txt` (UTF-8, a phrase
in each line, added to SPEAK), `readings.txt` (sentences prepared on a PC, kanji too, with the time and the pitch of every sound;
SPEAK lists them first), `voice.txt` (a voice of your own; both are made by `apps/chimera/tools/fit/say.py`, see its README) and `cmudict.txt` (word, tab, ARPAbet phones: the whole
[CMU dictionary](https://github.com/cmusphinx/cmudict) instead of the 570 built-in words).

If the processor does not keep up, the app changes to a lower sampling rate and remembers that; `cfg set app.chimera/rate 32000`
undoes it.

### V3D 3D Bench

Six scenes drawn by the 3D graphics chip: an app from the card that asks for that chip. Left/Right change the scene, Up/Down
zoom, **B** measures all, Space hides the text. From the shell it runs the lines of a file at its next start:

```sh
mkdir -p /sd/apps/data/v3dbench
echo scene 5 40 > /sd/apps/data/v3dbench/run.txt    # see "Hardware 3D (V3D)" for the commands
app v3dbench
cat /sd/apps/data/v3dbench/result.txt
```

Files `*.app` in `/sd/apps` belong to an older app format that is gone; delete them.

### Web

In kernels built with `--web` ([how](modules/web.md)). Shows web pages and pages on the card (`/sd/...`).
Scripts and modules run if the kernel also has the JavaScript engine (`--oxide`). They can draw on a canvas, in 2D, with WebGL 1 and with a part of WebGL 2 (at most 512x512 pixels, scaled to the canvas).
Many large sites use more of a browser than there is: they are shown, but their buttons may do nothing.

| Key | Does |
|---|---|
| **G** | type an address (`example.com` is taken as https, an address by number as http) |
| **Left / Right** | choose the previous / next link (its address is on the bottom line), field or button |
| **Enter** | open the link, press the button, type in the field; in a one-line field: send the form |
| **Tab / Shift + Tab** | next / previous field |
| **Up / Down**, **Space**, PgUp / PgDn, Home / End | scroll |
| **J / L** | move left / right what is wider than the screen: a table or code in a box first, then the page |
| **I** | load all pictures of the page (40 at a time); those in sight and on the next screen come by themselves, icon fonts too |
| **S** | save the page: as Markdown (the main text or all of it) or as JPEG (the whole page or what is shown) |
| **A** | ask ZClaw about the page (kernels with ZClaw): type a question, or nothing for a summary |
| **H** | hide the boxes that float over the page (headers, dialogs), or show them again |
| **R** | load the page again, asking the server whether what is kept still holds |
| **Esc** | in a field: leave it; stop loading; else the page before, and from the first page out of the app |

With an HDMI monitor the page is shown there only, in a maximised window with room for a page of 960x479 pixels at 1080p instead of 320x147, so sites lay themselves out as on a computer.
The built-in screen shows the title and address of the page, the chosen link, what is being loaded, how far down you are, and the keys. Make the window smaller (Alt + Enter), or unplug the monitor, and the page fits itself to the new size without being loaded again.
If drawing is too slow: `cfg set web.sharp 0` draws at half the resolution (from the next start of the app).
Animations with WebGL are drawn small (512 pixels at most) and enlarged by the display's hardware; `cfg set web.layers 0` puts them into the page as before.

A blue bar under a box or at the lower edge of the screen shows that there is more beside it. **L** moves the box of which most is in sight (or that with the chosen link) until its end, and then the page;
**J** goes the same way back. The horizontal wheel of a mouse does the same. A link or field you choose comes into sight by itself. Where a page itself hides what is beside the screen, there is nothing to move to.

Pages embedded in a page (videos, maps, cards) are shown as a box with the name of their site. Choose it like a link; Enter opens what is in it as a page of its own, and Esc comes back.
Notices and bars that a page fixes to the lower edge of the screen are at the end of the page instead, where they cover nothing.

While you type, all letters go to the field. Ctrl+J turns the Japanese input method on, if the kernel has it. A list opens with Enter; Up/Down change it directly.
Before a password goes out unencrypted, and before a form is sent a second time (R, Esc), the app asks. Files cannot be sent.

Saved pages go to `/sd/web`, named after the title; nothing is written over. For a JPEG of the whole page its pictures are loaded first (40 at most); it is as wide as the page is shown (320 pixels on the built-in screen), from its left edge, and at most 65,500 high.
In the shell, `web markdown [main] [FILE]` and `web jpeg [view] [FILE]` save the page that is open in the app.
`web read ADDRESS [links]` prints the main text of a page without opening the app, with its scripts run but without your cookies; `links` keeps the addresses of links. It does not work while the app is open.

**A** sends the main text of the page, without pictures and addresses of links, together with your question to the inference server you have chosen in Settings. It first shows which server that is and how much text goes there;
of a long page only the first 48 KB (`web.ask_kb`). Think of that on pages that only you can see. The answer comes in ZClaw's chat, and the questions after it can go on about the page until `/clear`. The page itself is not written to the history.

Files of pages are kept in memory and in `/sd/system/web/cache` (24 MB at most) as long as their servers allow, separately for each site.
Cookies and what pages store are kept in `/sd/system/web`, as plain text. `web cookies` lists the sites, `web forget [SITE]` deletes the cookies, storage and kept files of a site, or of all.
Setting `web.cookies`: 0 none, 1 until the app is closed, 2 (default) also on the card. It counts from the next start of the app.
Dates and numbers on pages follow the time zone of Settings and are written in English or Japanese. Pages cannot use the clipboard, notifications or the camera.

Where a site forbids code made from text (`Content-Security-Policy` without `'unsafe-eval'`), `eval()` and the like fail as in other browsers. The rest of such a policy is not obeyed yet.
A script that computes for 10 s without a pause is stopped; the page stays. If its scripts fail and leave an empty page, it is shown without them. Settings: `web.scripts=0` (none), `web.script_seconds` (1-60),
`web.script_mb` (their memory, default 64).

With a mouse: click a link or button, turn the wheel, back and forward buttons. `web ADDRESS` in the shell opens a page. Pages are shown in the built-in bitmap font,
or in a font that you put on the card: copy a `.ttf` or `.otf` with Japanese (for example BIZ UDGothic from Google Fonts) to `/sd/system/fonts/` and open the app again. It is used for
letters too; less text fits on the screen, but all kanji can be read. With several fonts there, `font.cjk` names the one to use.

### Shader Lab

A torus, sphere or cube drawn with programmable shaders: standard, toon, wood, lava, metal and water.
The CPU computes every pixel (ShapoGFX 3D, not the V3D). The top right corner shows the time per frame.

| Key | |
|---|---|
| Left / Right | shader |
| Up / Down | model |
| Enter | one core or four, to compare the time |
| Space | pause (no drawing at all until a key is pressed) |
| H | hide or show the text |
| Esc | back |

`shaderlab bench` in the shell times each shader on one core and on four and checks that both draw the
same picture; `shaderlab show 6 2` opens the app with shader 6 (water) on model 2 (sphere).

### できること (Tour)

The app **Tour** is the place to start: a list of things the device can do, each of which **Enter** really runs. Its texts are Japanese.

* Pictures: a fire drawn by a shader and turning cubes, both compiled from C on the device.
* Your own: the fire opens in zcode; change a number and press **F5** (Fn+5). The copy is `/sd/tour/fire.c`. Delete it to start again.
* Sora: requests to pick from a menu and send, for a picture or a chat. For a picture she may write without asking, only in the czgit
  worktree `/wt/tour`, which is made the first time. When it is ready, **Enter** plays it. These need the network and an inference server.
* A Python program, a scale of notes, battery and memory, and the most useful keys.

Items for zcode and ZClaw appear only when the kernel has them.

### czgit

Select a destination branch, then open 変更履歴 for the graph or 作業中の変更
for the attached worktree. Use Up/Down to move, Right or Enter to open,
and Left or Esc to return. Open a revision for its message, comparison,
branch, tag and replay actions. In a worktree, 追加 stages the file and
外す unstages it. Review 追加済みの差分 before committing. Pending conflicts
and rebase plans appear first. See [czgit](modules/apps.md#czgit).

The CardputerOS shell registers `git` as an alias for `czgit`. Both use the
same repositories and staging area. Use `git help` to list supported forms
or `git help diff` for a single command. Unsupported commands return a
nonzero exit status with a hint.

#### GitHub and other Git servers

~~~sh
git clone OWNER/REPO                 # GitHub; or https://HOST/OWNER/REPO, git@HOST:OWNER/REPO  [NAME]
cd /sd/wt/repo                       # /wt/repo in a czgitfs build
git pull                             # fetch, then fast-forward or merge
git config user.name "NAME"          # once, before the first push; both become public
git config user.email MAIL
git add FILE
git commit -m message
git push
~~~

In the app, open a branch and choose リモートから取り込む or リモートへ送る. The list of repositories has
リポジトリをクローン and リポジトリを新規作成. With a single repository the app opens it at once; Esc on its
branches shows the list. Esc stops a transfer.

**Repositories.** Each one is a file of its own, `/sd/git/NAME.db`, with its own branches and remotes. Its files are in the
worktree `NAME`, further worktrees are `NAME@TREE`.

~~~sh
git repo                             # the list
git init NAME                        # a new, empty one
git worktree add fix topic           # inside of /wt/NAME: /wt/NAME@fix on the branch topic
git --repo NAME log                  # from another directory
git repo remove NAME                 # deletes it with its worktrees
~~~

* `git repo remove` (リポジトリを削除 in the app) refuses while something would be lost: changes that are not committed, stashes,
  and commits that are on no server. `--force` deletes it anyway. The repository on the server stays.
* Commands work on the repository of the current directory. Elsewhere they take the only one there is.
* Don't rename or delete the files in `/sd/git` yourself. There can be 32 repositories.
* `git init` without a name makes the *local* store of earlier versions (`/sd/czgit.db`, or `/sd/czvfs.db` with czgitfs), whose
  worktrees have names without a repository. An existing one works as before, and `git repo` calls it `local`.

* **SSH key.** Public repositories need no login for reading. For a push or a private repository, the easiest way
  is the key of this device: `git auth --ssh` makes it if there is none and shows the public part, which is also
  in `/sd/system/ssh/id_ed25519.pub` (copy it over USB, SFTP or from the card). Add it on GitHub under Settings >
  SSH and GPG keys, which opens all your repositories, or as a deploy key of one repository (Settings > Deploy
  keys, with write access for a push). `git clone OWNER/REPO` still reads over HTTPS and changes to the key by
  itself when GitHub asks for a login. In the app, answer Yes when it offers the key, add it, press Enter.
  It is the key that `ssh` uses too. It has no passphrase: whoever has the card can use it, so delete it on
  GitHub if you lose the card.
* **Other SSH servers.** `ssh://USER@HOST:PORT/PATH` and `USER@HOST:PATH` work with OpenSSH if its
  `sshd_config` has `AcceptEnv GIT_PROTOCOL`. The first connection shows the server's key and asks, in the
  Terminal only; GitHub's key is built in. Where port 22 is blocked, use
  `ssh://git@ssh.github.com:443/OWNER/REPO`.
* **Token.** Instead of the key, make a personal
  access token on GitHub (a fine-grained one for the single repository, with Contents: Read and write) and
  enter it with `git auth github.com`, or in the app when it asks. It is kept as plain text in
  `/sd/system/git-credentials`: whoever has the card can read it, so give it few rights and an expiry
  date. `git auth help` shows both ways, `git auth` lists the hosts and the key, `git auth --remove HOST` deletes one.
  A saved token goes before the key for https addresses.
* **History.** A clone takes the default branch and its last 50 commits. `-b BRANCH`, `--depth N` and `--full`
  change that. One transfer holds up to 64 MiB.
* **Branches.** The clone says how many more the server has. `git ls-remote` lists them; `git fetch origin TOPIC` and
  `git branch TOPIC origin/TOPIC` get one. A repository holds up to 64 local branches; those of the server do not count.
* **The same repository twice** needs another name: `git clone URL NAME`.
* **An existing local history** goes to an empty repository with `git remote add origin URL` and `git push`. In the local store,
  which may hold branches of several servers, `git push origin` is refused for a branch of another one.
* **Files that are not shown.** Files over 256 KiB, submodules, and names that the card cannot hold are listed
  when you fetch, are not in the worktree, and stay as they are when you push. Symbolic links appear as text files.
* **Rejected.** `git pull` first when the server has newer commits. `git push --force` replaces only what you
  have fetched. `filter-repo` refuses commits that are on a server.
* Also: `git fetch [REMOTE [BRANCH]]`, `git branch -r`, `git push REMOTE NAME[:NAME]` (branch or tag),
  `git push --delete REMOTE BRANCH`, `git push -u` (remember the branch for `git pull`; the first push does so by itself),
  `git remote`, `git ls-remote`.

For virtual worktrees, build with `-D CZ_CZGITFS`. Run `czgit init`, then `czgit checkout main perf` and edit files
under `/wt/perf`. The experimental [czgitfs backend](modules/czgitfs.md)
uses a separate database. It supports replay, stash, history filtering and GC.
Filtering preserves checked-out files as untracked content in the database.
Use `czgit status --porcelain=v2`, `czgit diff --name-only`, `czgit diff --cached --stat`
and `czgit rev-parse HEAD` for scripts. See [the CLI and PC transfer guide](modules/czgitfs.md#エージェントから使うcli)
for supported fields, amend, and round trips via `tools/czgit_sync.py`.

## Shared SKK input

With [CZ_IME_SKK](modules/apps.md#shared-skk-input-optional-qemu), Terminal,
SSH Client, ordinary text dialogs and JSX Input fields start in ASCII.
Press Ctrl+J or Henkan to enter hiragana mode, as in a zcode document.
A dialog for Japanese, such as **J** in CHIMERA, starts in hiragana mode.
In Terminal and SSH this reserves Ctrl+J for SKK. Use Enter for a newline.
Ctrl+Space remains available to terminal programs and zcode completion.

Type `Nihongo` with an uppercase N and press Space to look up 日本語.
Space advances, `x` goes back, and Enter commits the candidate. Press Enter
again to submit the command. Esc returns to the reading and a second Esc
cancels it. Lowercase romaji commits kana directly. With no pending text,
`q` switches between hiragana and katakana and `l` returns to ASCII.
A box at the cursor shows the mode and pending text locally, with an HDMI monitor in the window on it as well as on the
built-in screen.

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
| Ctrl+O | Browse SD folders or open /wt/ in a czgitfs build. Choose `../` to go up |
| Ctrl+K (czgitfs) | Open a worktree from SD or review and stage the current saved worktree file |
| Ctrl+F / Ctrl+G | Find literal text / find the next match, using the current selection if present |
| Ctrl+Shift+V | Switch preview and source |
| Ctrl+Enter | Toggle the task on the current line |
| Shift+arrows, Ctrl+A | Select text, select all |
| Ctrl+X/C/V | Cut, copy, paste within the editor |
| Alt+B/I | Surround the selection with bold or italic markers |
| Ctrl+Z/Y | Undo or redo, up to 32 groups |
| Ctrl+S / Ctrl+Shift+S | Save / save under a new name |
| Esc | Cancel the current conversion or dialog, then return from the editor to ZClaw if opened there, otherwise Home. Unsaved edits stay in RAM. |
| Ctrl+M | Open the zcode menu. Choose Close editor to exit and confirm discarding unsaved changes |
| HOME | Keep an unsaved draft in RAM until the next launch in this boot |

Ctrl+S captures the current version and saves it in the background. You can
keep typing. Later edits stay marked as modified. Press Ctrl+S again to queue
the latest version. Only the last queued request is kept. A write failure
stops the queue. Check the error and save again. HOME allows the writer to
finish and keeps the draft in RAM. Wait for completion before opening another
document, using Save As again, closing the editor, or shutting down.

Open **Ctrl+M → Settings** to see the editor font. With the optional font pack,
use Up/Down to compare **Smooth** (default) and **Bitmap** (AA off, one screen
pixel per font dot). Enter applies and saves the choice for zcode. Esc cancels.
Bitmap uses 6×8 Latin and 12×13 Japanese glyphs, so line breaks can change.

With [czgitfs](modules/apps.md#editing-a-czgitfs-worktree), Save As accepts an
explicit worktree path like `/wt/radio/app.js` (256 KiB limit). Ctrl+K shows
the current branch and file. After staging, choose commit to record all staged
changes on the branch. The same dialog is available in czgit. Use Ctrl+J
for [SKK input](#shared-skk-input) in the dialog when enabled.

On SD, names are relative to `/sd`.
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
version also accepts okurigana. Type NemuI or SamuI to select 眠い or 寒い, then press Enter. Repack older dictionaries with skk_pack.py. The IME does not learn new words.

## TinyGL sketches

Write C code that draws with OpenGL calls, and run it without a PC. Open a `.c` file in zcode.
For a new one, press Ctrl+N and save it as `gl/NAME.c` (the folder must exist). The first F5 in an empty file fills
in a small sketch, the next one runs it. A sketch defines `void draw(float t)`, which runs for every frame, or is a GLUT
program with `main()`. Copy `examples/tinygl` to `/sd/gl` for samples. Programs for OpenGL 1.x on a PC run mostly unchanged:
[what there is, and what is missing](modules/tgl.md#opengl-1x).

| Keys in the editor | Action |
|---|---|
| F5 | Compile and run the current edits, saved or not |
| Ctrl+Enter | Compile only |
| Ctrl+E | Jump to the error |
| Ctrl+Space | Complete a name and show its declaration. On an empty spot: list everything |
| Ctrl+H | Show the declaration of the function at the cursor |

| Keys in the preview | Action |
|---|---|
| Tab or H | Metrics: panel, one line, off |
| Space / N | Pause / next frame |
| R | Start again |
| Arrows, Enter | For the sketch (`tglKey(KEY_LEFT)`, `glutSpecialFunc()`) |
| Letters, Space | For the sketch if it has a `glutKeyboardFunc()`. H, Space, N and R then do nothing else: use Tab and Esc |
| Esc | Back to the editor |
| HOME | Leave. The draft is kept |

The panel shows the frame rate, how busy the V3D and its 12 QPUs are, the CPU load, the time of the C code and of the
V3D's two passes, triangles, draws, memory, and the SoC temperature. The emulator has no V3D: it draws the edges
of the same triangles and shows `--` for the V3D.

A sketch can also bring a fragment shader, a short GLSL text as on Shadertoy, for the whole picture: `tglShader(tglFragmentShader(R"(...)"), uniforms, count)`.
The V3D computes every pixel, and F5 shows it at once; `examples/tinygl/shader.c` is a sample (about 30 fps), `moon.c` another one.
A shader can also draw into a picture that the next one reads, for things that flow or grow: `ink.c`, with `tglTarget()`, `tglPass()` and `tglTexture()`.
Picture files cannot be loaded. [The language and its limits](modules/tgl.md#shaders). The emulator computes such pictures on the CPU, in coarse blocks.
F5 in an empty `.c` file offers a starter with triangles or with a shader. Inside of the shader's text Ctrl+Space lists the GLSL functions.

In the shell, `tgl run /sd/gl/cube.c --shot /sd/cube.png` runs a sketch without showing it and prints the measurements as
JSON (`--vm` interprets the C code instead of compiling it to machine code, for comparison), `tgl check FILE.c` compiles it, and `tgl api rotate` looks up functions. These commands need no zcode.

`tgl.direct=1` in `/sd/system/settings.ini` lets the preview without metrics send frames to the LCD by DMA, which saves CPU
time for sketches that move the same shapes with matrices. It is off by default and has not been tried on the device yet.
Volume and other notices do not show while such a sketch runs.

To have a ZeroClaw agent write sketches (needs an `--oxide` build), copy `gl.mjs` and `sketch.mjs` from `examples/zclaw/` to `/sd/zclaw/` and put the webhook in
`/sd/zclaw/config.json` as `{"url": "https://HOST/webhook", "agent": "NAME", "secret": "..."}`:

```
node /sd/zclaw/gl.mjs /sd/gl/ring.c a spinning ring of coloured cubes
```

The script compiles and runs each answer on the device and returns errors and measurements to the agent, up
to three times. If the file exists, the agent changes that sketch and the result goes to `ring-2.c`.

In a ZClaw build, Sora does this in a czgit worktree: choose it with Ctrl+W, allow changes with Shift+Tab and ask for a 3D picture.
She writes the `.c` file, runs it, looks at the errors and the picture, and corrects it. Ctrl+O then opens it in zcode, F5 runs it.
See [examples/zclaw/README.md](../examples/zclaw/README.md) (Japanese).

## JavaScript on SD

With [CZ_NODE and its SD files](modules/apps.md#javascript-on-sd), run
`node /sd/main.js arg` or `node -e 'console.log(6*7)'` in the shell. Ctrl+C
interrupts the running program. To test a smaller budget, use
`node --memory-limit-mib=32 /sd/main.js`. Use trusted scripts only.

`process.memoryUsage.rss()` reads the current VM allocation counter in
bytes. This counts Oxide allocator blocks, including allocator overhead.
Native I/O buffers have their own budget.
`process.memoryUsage()` walks the heap. It reports the same counter as
`rss`, its high-water mark as `peakRss` and the budget as `memoryLimit`.
`arrayBuffers` and `external` count live buffer payloads once per backing
store, including those received from I/O. `heapTotal` is the remaining
portion of `rss` after subtracting these payloads. `heapUsed` counts
live heap data reported by Oxide.

The SD compiler packages the Node SDK with the application. Application functions
retain their source. SDK functions can omit source copies to conserve RAM.

This early Node.js subset supports ES modules, relative SD imports, top-level
await, console output, process arguments, microtasks, timers and
`import {setTimeout as sleep} from "node:timers/promises"`.

Both `node:buffer` and `buffer` select the same built-in module. Replace the
SD compiler with the matching build when updating the kernel. Supported subsets include

* `node:readline` and `node:readline/promises` support line events, async
  iteration and questions on byte streams. Use `crlfDelay: Infinity` for
  files. Decoding carries split UTF-8 characters between chunks. The async
  iterator pauses the input while the application catches up. A single
  line still needs to fit in memory.
* `process.stdin` delivers shell input as Buffer events when resumed.
  Ctrl+D ends input and Ctrl+C interrupts the script. Close the interface
  when done to stop receiving shell input. `process.stdout.write()` and
  `process.stderr.write()` both write to the current console. These provide
  basic stream operations. Raw terminal editing, history and completion
  are unavailable. Pass `terminal: false` or omit it.
* `node:string_decoder` and `string_decoder` provide `StringDecoder`.
  Call `write(view)` on each chunk and `end()` once at EOF to flush
  incomplete input. The decoder retains up to four bytes across chunks
  and can be reused after `end()`. It accepts Buffer encodings including
  UTF-16LE, Base64 and Base64URL.
* `Buffer`, UTF-8 `TextEncoder` and streaming `TextDecoder`. Buffer supports
  UTF-8, UTF-16LE, Latin-1, ASCII, hex, Base64 and Base64URL. `Buffer.slice()`
  shares memory. Use `Buffer.from(view)` to copy a Uint8Array.
  The globals `atob` and `btoa` are also available from `node:buffer`.
  They convert between Base64 and binary strings (one Latin-1 character
  per byte). Invalid input throws a DOMException named `InvalidCharacterError`.
  For Unicode text use `Buffer.from(text, "utf8").toString("base64")`.
  `isAscii(input)` and `isUtf8(input)` from `node:buffer` validate the
  visible bytes of a typed array or an ArrayBuffer without creating a
  string. A DataView is not accepted. ASCII decoding drops the high bit,
  Latin-1 preserves it and UTF-16LE ignores a final unpaired byte.
  `buf.write(text, offset, length, encoding)` returns the byte count.
  It shares a bounded native writer with `TextEncoder.encodeInto()`.
  UTF-8 writes stop before a character that would exceed the destination.
  `Buffer.byteLength()` counts bytes without allocating an encoded copy.
  For hex and Base64 it assumes valid input, so malformed text can give
  a larger count than the decoded buffer.
  `swap16()`, `swap32()` and `swap64()` reverse bytes in each word in place.
  `fill()` repeats a byte or encoded pattern, including partial final bytes.
  `copy()` handles overlapping views. For a range comparison use
  `buf.compare(target, targetStart, targetEnd, sourceStart, sourceEnd)`.
  Both ends are exclusive.
  Numeric reads and writes support both byte orders for integers up to
  six bytes, 64-bit BigInt, float and double. For example,
  `const next = buf.writeUInt32BE(value, offset)` returns the next
  offset. Use `buf.readUInt32BE(offset)` to read the value back.
  Search for a byte, string or Uint8Array with `indexOf`, `lastIndexOf`
  or `includes`. For example, `buf.indexOf("0d0a", start, "hex")` finds
  the next CRLF byte pair. Negative offsets count from the end of the view.
* `node:assert` and `node:assert/strict` provide equality, deep and partial
  comparisons, pattern matching, and exception and rejection checks.
  Use `import assert from "node:assert/strict"` for strict comparisons.
  `AssertionError` includes the original values and operator. Messages
  use compact previews without source excerpts or full colored diffs.
  Binary comparisons operate directly on each view's byte range.
* `node:events` includes EventEmitter, captureRejections, once, on and
  addAbortListener. For async iteration with `on`, set `close` to the
  events that end the loop. Set `highWaterMark` and `lowWaterMark` on
  sources with pause/resume to bound the backlog by event count.
  Without a watermark, queued events can exhaust the VM heap.
* Global timers and `node:timers` return handles. Call `unref()` to let
  a script exit while a timer is pending, `ref()` to keep it running,
  or `hasRef()` to check. Both timeout and interval handles support
  `refresh()` to restart the original delay, even after a one-shot
  callback fired. Clearing a handle prevents further refreshes. Use
  `clearTimeout(handle)` or `clearTimeout(+handle)` to cancel it within
  the same VM. Immediate handles use `clearImmediate(handle)`.
* `node:async_hooks` provides `AsyncLocalStorage` with `run`, `getStore`,
  `enterWith`, `exit`, `disable`, `withScope`, `bind` and `snapshot`.
  Promise continuations capture the context where they are registered,
  including native `await`. Timers, next ticks and sockets restore their
  context on dispatch. An HTTP socket checked out from the agent pool
  inherits the new request's context. For an event emitted by another
  context, use `AsyncLocalStorage.bind(listener)` at registration time.
  The low-level async ID and hook APIs are not available.
* `node:diagnostics_channel` provides named channels, `boundedChannel` and
  `tracingChannel` for synchronous functions, promises and callbacks.
  HTTP publishes `http.client.request.created`, `http.client.request.start`,
  `http.client.request.error`, `http.client.response.finish`,
  `http.server.response.created`, `http.server.request.start` and
  `http.server.response.finish`. The client response notification runs
  when headers arrive. To measure body transfer, observe the response's
  `end` event. Callbacks run synchronously, so keep them short. Unsubscribe
  to release listeners. Scoped stores must supply `withScope()` returning
  a disposable, as provided by `AsyncLocalStorage`.
* `node:perf_hooks` shares the global `performance` clock. Use `mark`,
  `measure` and the `getEntries*` methods for user timing. Clear retained
  entries with `clearMarks` and `clearMeasures` in long-running programs.
  `PerformanceObserver` batches mark, measure and function events on the
  immediate queue. `timerify` also times returned promises through settlement.
  Function entries are observer-only. Histogram creation, event-loop
  utilization and resource timing are unavailable.
* `structuredClone(value)` copies ordinary data, cycles, maps, sets, dates,
  regular expressions and ArrayBuffer views. It preserves shared backing
  stores within the copy. Transfer lists and host objects are unsupported.
* `node:timers/promises` (also `timers.promises`) supports cancellation, async intervals,
  `scheduler.wait()` and `scheduler.yield()`. A timer with `{ref:false}`
  runs while another timer or I/O handle keeps the event loop alive.
  Iterating slowly over an interval accumulates ticks as a counter.
* `node:console` shares the global console and exports `Console` for
  custom writable streams. The default stdout and stderr share the TTY.
  Formatting uses `util.formatWithOptions`. Tables measure text in
  terminal cells, including wide Japanese characters. Use arrays, plain
  objects, Maps or Sets for tables. Iterator previews, inspector profiling
  and colored inspection are unavailable. The five log levels publish
  their arguments on `console.log`, `console.info`, `console.debug`,
  `console.warn` and `console.error` through `diagnostics_channel`.
* `node:util` includes `promisify.custom`, callbackify, format,
  formatWithOptions, `parseArgs`, `isDeepStrictEqual(a, b, skipPrototype)` and a subset
  of inspect for plain objects and arrays. Deep comparison loads its SD
  module on first use and shares the implementation with `node:assert`.
  The command-line parser also loads on first use. By default it reads
  the arguments following the script name or the expression passed to
  `node -e`. Supply `args` to parse a different list. It supports grouped
  short flags, repeated values, defaults, `allowNegative`, `allowPositionals`,
  `strict` and `tokens`.
  `util.types` and `node:util/types` use Oxide object classes to identify
  typed arrays, boxed primitives, collections, generators and proxies.
  The VM exposes no External, KeyObject or CryptoKey values, so their
  predicates always return false.
  The runtime also provides POSIX `node:path` and `node:os`. Memory figures refer to
  the main heap. `process.env` is VM-local and initially empty.
* `process.nextTick` runs before Promise jobs after a CommonJS entry,
  timer or I/O callback. ES module evaluation and Promise callbacks are
  already in a microtask checkpoint, so their microtasks finish before
  queued ticks. Use `scheduler.yield()` to let I/O run between batches
  of work. Recursively scheduling ticks can starve timers and I/O.
  Immediate callbacks use the timer queue.
* Set `process.exitCode` to let pending work finish normally. A
  `beforeExit` listener can schedule more work and may run again after
  that work finishes. The `exit` event is synchronous. Calling
  `process.exit(code)` skips `beforeExit`, emits `exit` and stops this VM.
  Await file writes before exiting if the new contents must be saved.
* `URL`, `URLSearchParams`, `node:url` and local file URL helpers. This subset
  targets ASCII hostnames, IPv4, and local files. IPv6 and IDNA are unavailable.
  URL query pairs are parsed on first access to `searchParams`. Mutations
  are reflected in the URL when reading `search` or `href`.
* `node:querystring` provides parse/decode, stringify/encode, escape and
  unescape. Duplicate keys become arrays. Parsing stops at 1000 pairs by
  default. Set `maxKeys: 0` for unlimited pairs. Spaces encode as `%20`
  here and as `+` in `URLSearchParams`.
* `node:crypto` provides incremental SHA-256/384/512 and HMAC, randomBytes,
  randomUUID and timingSafeEqual. The Web Crypto subset covers getRandomValues,
  randomUUID and subtle.digest. Emulator tests cover API behavior and digest
  vectors only. Do not rely on emulator randomness for real credentials.

Use `node:net` for IPv4 TCP. Use `node:dns/promises` for asynchronous
name lookup or `node:dns` for callbacks. Both share the system resolver
and its cache. `getServers()` returns the configured IPv4 DNS servers.

```js
import dns from "node:dns";
const addresses = await dns.promises.lookup("localhost", {all:true});
dns.lookup("localhost", (err, address, family) => {
    if (err) console.error(err.code, err.hostname);
    else console.log(address, family);
});
```

The resolver returns one IPv4 address. With `all:true` the result is a
one-element array. Result order settings are shared within the VM and have
no effect on a single answer. Only zero lookup hints are supported.
`net.isIP`, `net.isIPv4`, `net.isIPv6` and literal lookups recognize IPv6
syntax. IPv6 name resolution and connections are unavailable.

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

Use `socket.address()` for the local IPv4 address, family and port of
a connected socket. The individual fields are `localAddress`, `localFamily`
and `localPort`. Their peer equivalents are `remoteAddress`, `remoteFamily`
and `remotePort`. `bytesRead` counts input before text decoding and
`bytesWritten` includes writes still queued. TLS counts application bytes.

`server.getConnections((err, count) => ...)` reports the active peer count
on the next tick. Set `server.maxConnections` to drop excess connections.
The `drop` event gives both endpoints. `server.close()` stops accepting
connections immediately and emits `close` after the accepted sockets close.

Pass an `AbortSignal` as `signal` to `new net.Socket({signal})`, the options
form of `connect()` (TCP or TLS), or `server.listen({port, signal})`.
Aborting a client destroys the socket and emits an `AbortError` with
`code === "ABORT_ERR"` and the signal reason as `cause`, followed by
`close`. Aborting a listener calls `server.close()` and lets existing
connections finish.

Data events deliver Buffer chunks. TCP sockets and HTTP messages use
`StringDecoder` for `setEncoding()`. Use `setEncoding("utf8")` to receive
text across segment boundaries. Keep each write buffer intact until the
write callback.

Use `socket.setTimeout(ms, callback)` or `net.connect({host, port, timeout:ms})`
to detect inactivity. Successful reads and writes refresh the deadline.
The `timeout` event leaves the socket open. Call `socket.destroy(error)`
to abort, or `socket.setTimeout(0)` to disable the timer. The optional
callback runs once. Pending timers are cleared when the socket closes.

Call `unref()` on a TCP server, TCP or TLS socket, or UDP socket to let
the script exit when no other work keeps it alive. The socket continues
receiving events while the VM runs. Call `ref()` to keep it alive again.
Both calls return the receiver and can be repeated. Accepted sockets
have their own references, independent of the listener.

Use `node:dgram` for IPv4 UDP. Bind explicitly to select a local address,
or let the first send allocate a port. The message event delivers one
Buffer and the sender's address, port, family and packet size. Keep the
outgoing buffer intact until the send callback. Closing waits for queued
sends to reach the local stack. UDP provides no delivery guarantee.

```js
import {createSocket} from "node:dgram";
const socket = createSocket("udp4");
socket.on("message", (data, peer) => {
    console.log(peer.address, peer.port, data.toString());
    socket.close();
});
socket.bind(0, "127.0.0.1", () => {
    socket.send("hello", socket.address().port, "127.0.0.1");
});
```

Connected UDP sockets support `connect`, `remoteAddress` and `disconnect`.
For multicast, bind on the wildcard address before joining a group. To
share the port, set `reuseAddr` on each socket. An explicit interface
address selects that local IPv4 interface. Without it the stack selects
the default interface, falling back to loopback if no link is configured.

```js
import {createSocket} from "node:dgram";
const receiver = createSocket({type:"udp4",reuseAddr:true});
receiver.bind(41234, () => {
    receiver.addMembership("239.42.3.1", "127.0.0.1");
    receiver.setMulticastInterface("127.0.0.1");
    receiver.once("message", data => {
        console.log(data.toString());
        receiver.dropMembership("239.42.3.1", "127.0.0.1");
        receiver.close();
    });
    receiver.send("hello", 41234, "239.42.3.1");
});
```

Closing leaves all joined groups. Local multicast delivery defaults to
enabled. Use `setMulticastLoopback(false)` to turn it off. Use `setTTL`
for unicast and `setMulticastTTL` for multicast (default 1, range 1–255).
IPv6, source-specific membership and `reusePort` are unavailable.

### CommonJS on SD

Both ES modules and CommonJS can use `process.getBuiltinModule("node:fs")`
or `process.getBuiltinModule("fs")` for synchronous access to the same
cached object as `require("fs")`. An unknown string returns `undefined`
without searching packages or relative paths. A non-string throws a
`TypeError`. Use `builtinModules` from `node:module` to list supported names.

Run `node /sd/scripts/entry.cjs` for CommonJS. Place unpacked packages in
`/sd/scripts/node_modules` or an ancestor's `node_modules`. The loader checks
`package.json` for `exports`. Without that map it checks `main` and falls
back to `index`. It loads JavaScript and
JSON files synchronously, with a 1 MiB limit per source file. Repeated
calls use `require.cache`. File and network operations started through the
asynchronous APIs still use the event loop.

An entry ending in `.js` or `.mjs` runs as an ES module. Use a default
import for a relative `.cjs` file or create a local require function.

```js
import {createRequire} from "node:module";
const require = createRequire(import.meta.url);
const ms = require("ms");
console.log(ms("2 days"));
```

Both `require` and ES module imports support bare package names, scoped
packages, package self-references and private `#` aliases in `imports`.
Maps support exact keys, wildcard patterns, arrays and conditions in
declaration order (`node`, `require` or `import`, and `default`). A local
map target must name the file including its extension. A blocked or
missing export does not fall back to a private file. Package metadata
is cached for the lifetime of the VM.

For bare package imports, `.js` runs as CommonJS unless the nearest
package declares `"type": "module"`. CommonJS packages expose a default
export shared with `require.cache`. Use `.mjs` or `"type": "module"` for
ES module packages. Native addons, requiring ES modules, URL targets in
package maps and npm installation are unsupported.

### Line input

```js
import {createInterface} from "node:readline/promises";
import {stdin, stdout} from "node:process";
import {createReadStream} from "node:fs";

const ui = createInterface({input: stdin, output: stdout});
let path;
try {
    path = await ui.question("File? ");
} finally {
    ui.close();
}
const input = createReadStream(path);
const lines = createInterface({input, crlfDelay: Infinity});
try {
    for await (const line of lines) console.log(line);
} finally {
    lines.close();
    input.destroy();
}
```

Use `node:readline` for callback-style `question(query, callback)`.
The callback receives the answer directly. The Promise variant accepts
`{signal}` and rejects on cancellation. Cursor helpers and the Promise
module's `Readline` batch writer emit ANSI sequences to the supplied output.

### Fetch and files

For a bounded-memory HTTP or HTTPS download, pass the unread response
body directly to `writeFile`. Check the status first. A 404 also has a body.

```js
import {writeFile} from "node:fs/promises";
const cancel = new AbortController();
const signal = AbortSignal.any([cancel.signal, AbortSignal.timeout(60000)]);
const response = await fetch(process.argv[2], {signal});
if (!response.ok || !response.body) {
    await response.body?.cancel();
    throw Error("HTTP " + response.status);
}
await writeFile("/sd/download.bin", response.body, {signal});
```

Call `cancel.abort(reason)` from a UI handler to stop the download early.
The first source to abort determines `signal.reason`. Passing the same signal
to both operations covers the final SD writes until the commit starts.

Fetch resolves at headers. An abort, a short Content-Length body or an
unfinished chunked message rejects the body read. A close-delimited response
has no declared size to check. Use a trusted digest or application-level
validation when completeness matters. Consume or cancel every body.
Leaving a large response unread pauses the socket and can keep the VM alive.
For manual processing use `for await (const bytes of response.body)` or
`response.body.getReader()`. These are single-use byte streams. The convenience
readers `bytes()`, `text()`, `json()`, `blob()` and `arrayBuffer()` buffer the entire body.
`bytes()` returns a Uint8Array. `json()` uses the Oxide JSON parser. The returned object is fully materialized.

`Response.json(value, init)` serializes a value and defaults to
`application/json`. `Response.redirect(url, status)` creates a redirect
with a Location header, and `Response.error()` creates a status-zero
error response. A HEAD response and statuses 204, 205 and 304 have a
null body. Reading them as text returns an empty string without setting
`bodyUsed`. Check `response.body` before passing it to a stream consumer.

Call `response.clone()` before reading or locking the body. The copies
have independent headers and byte streams. Headers on network responses,
redirects and error responses are immutable. Consume both branches at
similar rates or cancel the unused branch. Otherwise its queue may grow
to the size of the entire response.

`node:stream/consumers` provides `arrayBuffer`, `blob`, `buffer`, `bytes`, `text`
and `json` for async iterables. These helpers also keep the full result in
memory. For large downloads, pass `response.body` directly to `writeFile`
as above to stream into an atomic replacement.

`node:stream/web` and `stream/web` share the global `ReadableStream`,
`WritableStream` and `TransformStream` constructors. The runtime loads the
implementation from SD on first use. Fetch response bodies and Blob streams
support byte readers (`getReader({mode:"byob"})`), `tee()`, `pipeThrough()`
and `pipeTo()`. Release a reader's lock after reading or cancelling. Consume
both branches of a tee promptly, since a slower branch can buffer the rest
of the download.

Use `Readable.toWeb()` and `Writable.toWeb()` from `node:stream` to connect
Node streams to `pipeTo()`. For example, `await response.body.pipeTo(
Writable.toWeb(createWriteStream(path)))` waits for the atomic replacement.
If the source fails, the default pipe aborts the destination and discards
the staged file. Use `Readable.fromWeb()` or `Writable.fromWeb()` for the
reverse direction. Set `objectMode:true` for arbitrary objects.
`Duplex.toWeb()` returns a readable and writable pair. `Duplex.fromWeb()`
accepts such a pair, including a `TransformStream`.

`Blob` and `File` are globals and exports of `node:buffer`. A Blob snapshots
in-memory input. Its `slice()` shares storage, while `bytes()` and
`arrayBuffer()` return independent copies. Each `stream()` provides a fresh
byte stream with async iteration, `getReader()` and `cancel()`.
Fetch sends Blob and File bodies in chunks
of up to 16 KiB and waits for drain when the socket queue fills.

Use `openAsBlob` to upload a file larger than the JS heap. The file
stays on disk even when sliced or added to a multipart form.

```js
import { openAsBlob } from "node:fs";
const body = await openAsBlob("/sd/file.bin", { type: "application/octet-stream" });
await fetch(url, { method: "POST", body });
```

Keep the source unchanged until the last read finishes. Each read opens
the file again and detected changes raise `NotReadableError`. FAT can
miss same-size edits when the timestamp and first cluster are unchanged.
Use `stream()` for bounded memory. Calling `text()`, `bytes()` or
`arrayBuffer()` collects the entire selected range.

Pass a `FormData` directly to fetch. Leave Content-Type unset so the
generated boundary matches the body. For example, to send a file and
two values under the same field name, use

```js
const fields = new FormData();
fields.append("tag", "notes");
fields.append("tag", "draft");
fields.append("file", new Blob(["hello"], {type:"text/plain"}), "note.txt");
const request = new Request(process.argv[2], {method:"POST", body:fields});
const response = await fetch(request);
```

The request snapshots the fields and shares immutable file bytes. Uploads
use the same bounded writes as Blob bodies. Text fields and part headers
are encoded in memory. `request.clone()` provides an independent reader
before the body is locked or consumed. Both `request.formData()` and
`response.formData()` read the whole body once, accepting multipart/form-data
and application/x-www-form-urlencoded. File parts become in-memory `File`
objects. Use `form.getAll("tag")` to retrieve repeated fields in order.

Fetch automatically decodes `Content-Encoding: gzip`, `x-gzip` and `deflate`
as the body is read. Response headers still describe the encoded bytes.
Unsupported encodings leave the entire body encoded. More than five
encodings reject the request. Range requests default to `Accept-Encoding:
identity`. Use `node:http` or `node:https` to read the original wire payload.

For a gzip **file** whose contents remain compressed after HTTP decoding,
use a pull-based pipeline. Set the output limit to the largest file the
application expects. Skip this extra step for plain data served with
`Content-Encoding: gzip`.

```js
import {createGunzip} from "node:zlib";
import {pipeline} from "node:stream/promises";
import {createWriteStream} from "node:fs";
const response = await fetch(process.argv[2]);
if (!response.ok || !response.body) {
    await response.body?.cancel();
    throw Error("HTTP " + response.status);
}
await pipeline(response.body, createGunzip({maxOutputLength: 8 * 1024 * 1024}),
               createWriteStream("/sd/download.bin"));
```

The file is published only after the gzip trailer checks pass. Truncation,
checksum errors and output limit failures discard the staged file.
`node:zlib` provides gzip, gunzip, deflate, inflate, deflateRaw, inflateRaw
and unzip in callback, Sync and pipeline forms. Options include compression
`level` and `maxOutputLength`. Sync calls occupy the JS thread. Callback and
Sync helpers collect the entire result. Use `pipeline` for large transfers.
Manual flush, dictionaries, Brotli and Zstd are currently unsupported.

`node:stream/web` also exports the global `CompressionStream` and
`DecompressionStream` constructors. Both accept `gzip`, `deflate` and
`deflate-raw`. For example, a gzip file on SD can be expanded into an
atomic replacement without holding the full output in memory.

```js
import fs from "node:fs/promises";
const file = await fs.open("/sd/input.gz");
const data = file.readableWebStream({autoClose:true});
await fs.writeFile("/sd/output.bin", data.pipeThrough(new DecompressionStream("gzip")));
```

Use `node:zlib` for an explicit output limit. For UTF-8 text,
`TextEncoderStream` preserves surrogate pairs across chunk boundaries.
`TextDecoderStream` accepts `fatal` and `ignoreBOM` and handles split
UTF-8 sequences. Both are globals and exports of `node:stream/web`.

Use `duplex:"half"` to send a byte stream or async iterable as a fetch
request body. The socket uses HTTP chunk framing and pulls more input
after queued bytes drain. For example, to upload a file from SD,

```js
import fs from "node:fs/promises";
const file = await fs.open("/sd/input.bin");
const response = await fetch(url, {
    method:"POST", duplex:"half", body:file.readableWebStream({autoClose:true})
});
console.log(response.status, await response.text());
```

Redirects default to follow (20 hops, no HTTPS downgrade). Streaming
requests can follow a 303 as GET. Other redirects with a location reject
because the body cannot be replayed. Manual and error modes are available.
Cloning a streaming Request tees its body and can buffer data on the slower
branch. Aborting cannot undo bytes already received by the server.

Use `await fs.open(path, "r")` with `node:fs/promises` for sequential or
positioned reads. `handle.read()` returns a buffer and a byte count. Each
read transfers up to 64 KiB. A position leaves the sequential cursor
unchanged. `handle.readFile()` loads the remaining bytes into memory.

`await fs.open(path, "w")` stages a replacement starting from an empty file.
Positioned writes leave the sequential cursor unchanged. Gaps are filled
with zeroes and consume space on SD. Use `readv()` or `writev()` for an
array of views. They transfer data in order without joining the buffers.

Open with `"r+"` to edit an existing file. Opening copies the current file
to a private SD file in 4 KiB blocks under the VFS lock. Allow room for a
full copy. Closing without writing discards the copy. Use `"w+"` to start
with an empty replacement and read back your changes. Both modes share a
cursor for sequential reads and writes. Other opens see the previous
version until publication. When several editors write independently,
the last replacement published wins.

`fs.promises.truncate(path, length)` and callback `fs.truncate` stage
only the retained prefix and zero-fill any extension. The original must
exist. `handle.truncate(length)` resizes the private file and preserves
the sequential position even beyond the new end. Omitting the length or
passing a negative length selects zero. Truncating an append handle
turns it into a full replacement for publication, so concurrent changes
made after the resize can be overwritten at close.

`handle.sync()` and `handle.datasync()` both use the filesystem sync
operation. For a writer they flush the private file only. Neither publishes
the new content or makes a pending transaction recoverable after power loss.

`await fs.open(path, "a")` stages only the suffix and ignores write
positions. At close it copies the latest destination and the staged suffix
into a replacement under the VFS lock. Concurrent append handles therefore
publish in close order. Allow space for both the suffix and the complete
replacement. On a handle, `appendFile()` uses the mode chosen at open.

With `"a+"`, reads start at byte zero and see a private snapshot plus
the handle's own appends. A positioned write appends while preserving
the read cursor. A sequential write moves the cursor to the new end.
Only the suffix is merged at close. Allow SD space for the snapshot
including the suffix and the complete replacement.

Use `"wx"`, `"wx+"`, `"ax"` or `"ax+"` for exclusive creation. If a
destination already exists, open rejects with `EEXIST`. The destination
is checked again when closing. A concurrent file creation can therefore
make close reject with `EEXIST`. The other file stays intact. Equivalent
numeric combinations from `node:fs.constants` or `node:fs/promises.constants`
are also accepted. For example, `O_CREAT | O_APPEND | O_RDWR` selects `"a+"`.

Always await `close()` to publish. It waits for queued operations and
rejects after a failed write, discarding the staged data. An unclosed
stage is discarded at VM shutdown. Handles share the eight reader and
eight writer slots with streams.

Callback `node:fs` exposes `open`, `read`, `write`, `readv`, `writev`,
`fsync`, `fdatasync`, `ftruncate` and `close`. Use an fd from `fs.open`,
`FileHandle.fd` or an open read stream in the same VM. These numbers
share the handle's cursor and queue. They expire when close starts.
Callback `readFile`, `writeFile` and `appendFile` also accept an fd and
leave it open. Open with an append flag to append at EOF. File permission
modes are unsupported. Keep buffers unchanged until the callback runs.
For writers, check the close callback for the final publication result.

For synchronous path queries, `node:fs` provides `existsSync`, `accessSync`
(existence only), `statSync`, `realpathSync`, `readdirSync` and `readFileSync`.
They accept strings, UTF-8 Buffer paths and local file URLs.
`readFileSync` reads the whole file with read-only flags, returning a Buffer
or a string when an encoding is supplied. `statSync` supports
`{throwIfNoEntry:false}`. `readdirSync` supports
recursive traversal and Dirent results.

`fs.statfs(path, cb)`, `fs.promises.statfs(path)` and `fs.statfsSync(path)`
accept an existing file or directory on a mounted volume. Pass
`{bigint:true}` to obtain integer fields as BigInts. Available bytes are
`bavail * frsize`. FAT uses the cluster size and RAM accounts in bytes.
Both report zero for inode counts. The result is a snapshot. Atomic
replacement may need space for both old and staged data until commit.

`FileHandle.stat()`, `fstat` and `fstatSync` report the size visible to
the open descriptor, including completed private writes and truncations.
They preserve the cursor. Path-based `stat` and `statSync` continue to
see the published file. A write-only append handle counts the currently
published prefix plus its pending suffix. A readable append handle uses
its snapshot. All stat variants return numeric `size`, `mtimeMs`, a Date
in `mtime` and file type predicates. With `{bigint:true}`, `size` and
`mtimeMs` are bigints and `mtimeNs` is also available. Timestamp precision
is limited by the filesystem. FAT reports the last directory timestamp
and may lag writes until sync. POSIX mode, owner and inode are unavailable.

`openSync` returns a descriptor shared with the callback APIs. Use
`readSync`, `writeSync`, `readvSync`, `writevSync`, `ftruncateSync`,
`fsyncSync`, `fdatasyncSync` and `closeSync` on it or on a FileHandle's fd.
Wait for outstanding asynchronous operations on that descriptor first.
A synchronous call throws `EBUSY` while they are pending. Positional
transfers preserve the cursor. `readFileSync`, `writeFileSync` and
`appendFileSync` also accept an fd and leave it open. Open in append mode
for writes at EOF. Flushing a descriptor syncs its private file. Closing
publishes it on success and discards it after a failed write.

With a path, `writeFileSync` and `appendFileSync` accept strings and ArrayBuffer views.
The synchronous call borrows the supplied view and writes
in 16 KiB blocks to a private file, syncs it and publishes the result on
success. The same staging rules apply with `flush: false`. Writable flags
include exclusive creation (`wx`, `ax`) and in-place edits of a private
snapshot (`r+`). The synchronous path API also includes `copyFileSync`,
`truncateSync`, `renameSync`, `unlinkSync`, `rmdirSync` (empty directories),
`mkdirSync` and `rmSync`. The last two support recursive operation. Directory
trees change one entry at a time. Permission modes and synchronous removal
retries are unavailable.

Synchronous file calls run on the VM thread until the first asynchronous
file request. From then on they wait in the same file queue to preserve order.
Timers, Promise callbacks and socket handlers in that VM wait until the
call returns. Other OS tasks can run. Use the asynchronous APIs for
long transfers or when the same script must handle network traffic.

`node:fs/promises` and `node:fs`'s `promises` support readFile, writeFile,
appendFile, copyFile, cp, stat, readdir, mkdir (including recursive),
access (existence), rename, unlink, rm and rmdir (empty directories).
Relative paths use the shell working directory. Writes and appends publish
a complete replacement after sync and close. Leave space for the entire new
file. Appending copies the old content. Streaming saves release the VFS lock
between writes. Concurrent successful replacements use the last published
version. Ordinary writes and appends keep the lock throughout.
Cancellation before publication discards the staged version. Completed writes
remain committed. There is no multi-file transaction, power-loss protection,
user isolation, or private storage. See [storage](modules/storage.md).

`realpath(path)` checks existence and returns a normalized absolute path.
The VFS has no symbolic links. FAT spelling and short aliases are preserved.
`mkdtemp(prefix)` appends six random characters and creates the directory
exclusively, retrying name collisions. Both accept strings, UTF-8 Buffers
and local file URLs. Pass `{encoding:"buffer"}` for a Buffer result.
Callback forms include `fs.realpath.native` and `fs.mkdtemp`.

With `node:fs/promises`, use `mkdtempDisposable` to remove the directory
and its contents on scope exit. You can also call `await temp.remove()`.
Declare handles after the directory so they close before removal.

```js
import {mkdtempDisposable, open} from "node:fs/promises";
{
  await using temp = await mkdtempDisposable("/tmp/build-");
  await using file = await open(temp.path + "/input", "w");
  await file.writeFile("example");
}
```

Disposal of a file handle awaits `close()`. A successful write is published
on close even if unrelated code throws. Failed writes discard their stage.
Directory cleanup requires normal scope unwinding and does not run after
power loss or forced VM termination.

Use `await fs.cp(src, dest, {recursive:true})` for a directory tree.
The optional `filter(source, destination)` can return a promise. Returning
false skips the entry and its descendants. Existing files are replaced
by default. Set `force:false` to skip them, or combine it with
`errorOnExist:true` to report a conflict. Use long filenames on SD.
FAT short aliases and timestamp preservation are unsupported for copies.
Each file is published separately, so earlier copies remain on failure.

`await fs.rm(path, {recursive:true, force:true})` removes a tree and
ignores a missing path. Recursive removal supports `maxRetries` and
`retryDelay` in milliseconds. A failure may leave part of the tree.
The worker refuses to remove a mount point.

`readFile` returns a Buffer by default. Pass a Buffer encoding such as
`"utf8"`, `"utf16le"`, `"hex"` or `"base64"` to get a string. UTF-8 path
reads without a signal use the direct native decoder. Other encoded reads
decode in 64 KiB chunks and still materialize the entire result.
`writeFile` and `appendFile` accept strings, binary views and synchronous
or asynchronous iterables of chunks. Encoding applies to each string
separately. Binary views preserve their byte offset and length. For
`createWriteStream`, set `encoding` at creation or use
`setDefaultEncoding()` for subsequent string writes.

For path destinations, `writeFile` defaults to `{flag:"w"}` and
`appendFile` to `{flag:"a"}`. Use `{flag:"wx"}` to save a download only
if the destination is absent, or `{flag:"r+"}` to overwrite the beginning
of an existing file while keeping its remaining bytes. The same writable
open modes apply to `createWriteStream` using the plural option `flags`.
Exclusive creation checks the destination again at publication. A failed
exclusive save cancels the fetch reader. An existing FileHandle keeps
the mode selected by `open()`.

`createWriteStream(path, options)` returns an `fs.WriteStream` with
`pending`, `fd` and `bytesWritten`. Pass `{fd}` with a numeric descriptor
or FileHandle to use its current cursor and ignore the path. The equivalent
handle method is `handle.createWriteStream(options)`. The `start` option
sets a byte position and preserves the shared cursor. Append mode always
writes at EOF.

By default, successful `finish` includes closing and publishing the file.
With `autoClose:false`, wait for `finish` before reusing or closing the
handle. `flush:true` syncs the private file at finish in that mode.
Publication still requires close. While a writer is active, another writer
stream, synchronous descriptor operations and a direct handle close fail
with `EBUSY`. Use `stream.close()` to finish and close. Abort or destroy
before finalization discards the entire private file and closes the handle,
including when `autoClose:false` was requested.

For path-based `readFile`, `writeFile` and `appendFile`, pass
`{signal: controller.signal}` to request cancellation. The runtime checks
between transfers. A file abort also cancels a pending fetch body read.
Custom iterators must settle their own pending `next()` calls. An iterator
failure or cancellation before commit discards the staged changes. Once
the final commit has been submitted, cancellation may be too late.

```js
import {writeFile} from "node:fs/promises";
async function* rows() {
    yield "name,value\n";
    yield "温度,23\n";
}
await writeFile("/sd/report.csv", rows(), {encoding:"utf8"});
```

Use `opendir` to iterate large directories. Each call to `read()` returns
a `Dirent` or null at EOF. Close the directory after manual reads.
`for await` closes it automatically, including on `break`. The default
batch holds 32 entries. The worker caps each transfer at 128. With
`recursive: true`, it keeps one open directory and a list of pending
subdirectory paths. Eight directory handles can be open per VM.

`fs.opendirSync()` returns the same `Dir` type. Both opening methods support
`readSync()`, `closeSync()` and automatic cleanup with `using`. Sync and async
reads share a cursor. Wait for pending reads before calling a sync method
to avoid `ERR_DIR_CONCURRENT_OPERATION`.

```js
import {opendir} from "node:fs/promises";
const dir = await opendir("/sd", {bufferSize: 8});
for await (const item of dir) {
    if (item.isFile()) console.log(item.parentPath, item.name);
}
```

`readdir` collects the entire listing. Plain names are sorted for a
single directory. Use `withFileTypes: true` for Dirent objects,
`recursive: true` to include descendants and `encoding: "buffer"` to
receive names as UTF-8 bytes. Both APIs also have callback forms.

`fs.promises.copyFile(src, dest, mode)` and callback `fs.copyFile` use
the file worker. It copies in 4 KiB blocks directly between filesystem
handles and releases the VFS lock between blocks. The destination is staged
on its own mount and published after sync and close. An existing destination
is replaced by default. `COPYFILE_EXCL` rejects an existing destination.
`COPYFILE_FICLONE` falls back to a byte copy and `COPYFILE_FICLONE_FORCE`
rejects with `ENOTSUP`. Metadata and a snapshot of concurrent in-place
changes to the source are not provided.

Use `createReadStream` for files larger than the VM heap. The worker opens
the source once and reads on demand. Each chunk is at most 64 KiB. Use
`highWaterMark` to request smaller chunks. The optional `start` and `end`
are inclusive byte offsets, including when decoding UTF-8. The default
output is Buffer. Use `encoding: "utf8"` or call `setEncoding()` before
reading to receive strings in any supported Buffer encoding. Passing an AbortSignal
or breaking out of a `for await` loop closes the source on cancellation.
Pass `{fd}` to read from an open descriptor or FileHandle in the same VM.
The path is ignored and the stream skips the `open` and `ready` events.
`handle.createReadStream(options)` uses the same implementation. With an
existing handle, setting `start` preserves the shared cursor. Omitting it
advances the cursor and counts `end` from the first byte read.
The stream closes the descriptor by default. Set `autoClose:false` to
keep it open after normal EOF, then close the handle yourself. Explicit
destruction and early iterator exit still close it.

`handle.readableWebStream()` creates a byte stream at the current cursor.
Each handle can create one such stream. It supports BYOB readers. By default
the handle stays open after EOF or cancellation. Set `{autoClose:true}`
to close it automatically. Closing the handle ends the stream.

`handle.readLines(options)` returns a `readline.Interface` over the same
stream with `crlfDelay: Infinity`. It accepts byte ranges, `highWaterMark`,
an abort signal and `autoClose`. A line can span many chunks. The longest
line must still fit in memory. The interface stops its private stream on
early exit from `for await`. Use `autoClose:false` to keep the handle for
further reads after EOF or a break. Read-ahead can advance the shared
cursor past the last line delivered, so specify `start` to preserve it.

```js
import {open} from "node:fs/promises";
await using file = await open("/sd/log.txt");
for await (const line of file.readLines({highWaterMark: 8192})) {
    if (line.startsWith("ERROR")) console.log(line);
}
```

```js
import {open} from "node:fs/promises";
const handle = await open("/sd/input.bin");
try {
    const header = handle.createReadStream({start:0, end:15, autoClose:false});
    for await (const bytes of header) console.log(bytes.toString("hex"));
} finally {
    await handle.close();
}
```

```js
import {createReadStream, createWriteStream} from "node:fs";
import {pipeline} from "node:stream/promises";
await pipeline(createReadStream("/sd/input.bin"), createWriteStream("/sd/copy.bin"));
```

For a transform pipeline use `node:stream/promises`. The default write stream
publishes atomically on successful finish. A failed transform discards the
unpublished file. Callback versions of the file operations use the same worker.

```js
import {createWriteStream} from "node:fs";
import {Readable, Transform} from "node:stream";
import {pipeline} from "node:stream/promises";

const upper = new Transform({
    transform(chunk, encoding, done) {
        done(null, chunk.toString().toUpperCase());
    }
});
await pipeline(Readable.from(["one", "two"]), upper,
    createWriteStream("/sd/example.txt", {atomic: true}));
```

Pass `{signal: controller.signal}` as the final argument to the promise
version of `pipeline` to cancel a transfer. The pipeline cancels a blocked
fetch reader and waits for the staged file to be discarded before rejecting
with `ABORT_ERR`. Once the final commit has been submitted to the worker,
the save result wins. Use `{end:false}` to leave the destination open
and call `end()` yourself when ready to publish.

`createWriteStream` accepts a signal directly. Use
`stream.addAbortSignal(signal, stream)` to attach one to an existing
Readable or Writable. Cancelling `stream/promises.finished(stream,{signal})`
only stops the wait. The callback form `stream.finished(stream, callback)`
returns a function that removes the observer.

`pipeline()` also accepts a Web `ReadableStream`, intermediate
`TransformStream` stages and a `WritableStream` destination. For example,
the following saves the transformed bytes only after every stage succeeds.

```js
import {pipeline} from "node:stream/promises";
import {createWriteStream} from "node:fs";

await pipeline(response.body, new TransformStream(), createWriteStream(path));
```

`finished()` observes a Web reader or writer's stream even when locked,
without consuming data or acquiring a lock. Passing a signal to `finished`
cancels that wait alone. Use `addAbortSignal(signal, stream)` to error the
stream itself. For a Web stream created by `Writable.toWeb()`, this also
destroys the underlying Node writer and discards an uncommitted SD stage.

Readable supports iterables and fetch bodies. Chain `pipe()` through
`Transform`, `PassThrough` or a zlib codec. One source can feed multiple
writers and waits for every blocked writer to drain. Use `unpipe(dest)` to
detach one writer, or `unpipe()` to detach all. With `{end:false}` the
writer stays open until you call `end()`. Start consuming transform output
before waiting for write callbacks, as the consumer drives the transform.

Use `isReadable`, `isWritable`, `isDisturbed` and `isErrored` from
`node:stream` to inspect stream state. A fetch body becomes disturbed on
the first read or cancellation. Acquiring a reader alone leaves it fresh.
`getDefaultHighWaterMark(objectMode)` and `setDefaultHighWaterMark(objectMode, value)`
control defaults for new streams in this VM. Initial defaults are
16 KiB for bytes and 16 items in object mode. Explicit limits and the
64 KiB file reader default take precedence.

Use `cork()` on a Writable or Duplex to queue small writes together.
Pair each call with `uncork()`. Calling `end()` releases all levels.
The `writev(entries, done)` hook receives ordered chunk and encoding
pairs. SD write streams pack these into 16 KiB blocks before submitting
them to the file worker. Uncork regularly and respect backpressure.
Waiting for `drain` while still corked can stall the writer.
Publication still waits for a successful final close.

On this runtime a failed source destroys attached writers to discard staged
files. If the last writer fails, the source is cancelled to release its file
or fetch reader. Use `pipeline()` for a single promise covering the transfer.

Use `map`, `filter`, `flatMap`, `drop` and `take` to produce another
Readable. Consume it with `forEach`, `reduce`, `some`, `every`, `find` or
`toArray`. Only use `toArray` when the entire result fits in memory.
The operators load from SD on first use.

```js
import {createReadStream} from "node:fs";
const sizes = createReadStream("/sd/input.bin", {highWaterMark:4096})
    .take(16).map(chunk => chunk.length);
console.log(await sizes.reduce((total, n) => total + n, 0));
```

For asynchronous callbacks, `map` preserves input order. Its
`concurrency` limits running callbacks and `highWaterMark` controls
additional queued results in items. Pass `{signal}` to cancel and use
the signal supplied to the callback for its own asynchronous work.

Use `new Readable({read(size) { ... }})` or override `_read(size)` to
provide a source. Push data immediately or from a later callback. When
`push(chunk)` returns false, stop producing until the next read request.
Call `push(null)` for EOF. The high-water mark is a threshold, so producers
must also bound the size of individual chunks.

Use `readable.setEncoding("utf8")` or the `encoding` option to receive
strings. Setting the encoding converts queued unread bytes as well.
`readableEncoding` reports the normalized encoding or `null` for binary
output. In text mode, `read(n)`, `readableLength` and the high-water mark
count UTF-16 code units. A split character or Base64 group stays in the
decoder until the next chunk or EOF. File offsets and `bytesRead` still
count bytes. The `defaultEncoding` option specifies how to interpret
strings passed to `push()` without an explicit encoding.

```js
import {Readable} from "node:stream";
let next = 0;
const source = new Readable({
  objectMode: true, highWaterMark: 4,
  read() {
    while (next < 100) {
      if (!this.push({id: next++})) return;
    }
    this.push(null);
  }
});
for await (const record of source) console.log(record.id);
```

For manual consumption, `read(size)` takes buffered bytes, or one item
in object mode. It returns `null` while waiting for more data. The last
read can be short at EOF. File and web readers still fetch asynchronously.
Use the `readable` event instead of polling. A slice within a Buffer
shares its storage. Reading across buffers allocates a contiguous result.
Requesting a larger size raises the high-water mark, so choose a size
that fits the VM budget.

Use `source.unshift(chunk)` to put unused data back before the next read.
For example, after parsing a header, `source.unshift(block.subarray(end))`
keeps the remaining bytes in the original Buffer. Leave that storage
unchanged until consumed. Multiple calls return the last chunk first.
Return any bytes before the `end` event. The return value reports whether
the stream can accept more data under its high-water mark.

```js
import {createReadStream} from "node:fs";
import {finished} from "node:stream/promises";
const source = createReadStream("/sd/input.bin", {highWaterMark: 4096});
let total = 0;
source.on("readable", () => {
  let chunk;
  while ((chunk = source.read(1024)) !== null) total += chunk.length;
});
await finished(source);
console.log(total);
```

Use `source.iterator({destroyOnReturn:false})` to stop a loop early
and continue later with the same stream. This retains its cursor, including
the current position of an open file. Consume to EOF or call `destroy()`
when done. Use one consumer at a time. While an iterator or a flowing
data listener owns the stream, manual reads return `null`.

`Readable.from(iterable)` preserves object references by default. Set
`objectMode: false` for byte input. On a Writable or Transform, set
`objectMode: true` to count queued items instead of bytes. The default
object limit is 16. A Transform can switch modes on either side:

```js
import {Readable, Transform} from "node:stream";
import {pipeline} from "node:stream/promises";
import {createWriteStream} from "node:fs";

const lines = new Transform({
    writableObjectMode: true,
    writableHighWaterMark: 4,
    transform(row, encoding, done) {
        done(null, JSON.stringify(row) + "\n");
    }
});
await pipeline(Readable.from([{id: 1}, {id: 2}]), lines,
               createWriteStream("/sd/rows.jsonl"));
```

Use `readableObjectMode` to emit records from bytes. A common
`highWaterMark` overrides the side-specific settings. A null chunk is
reserved for end of input.

For a transform that expands one input into many outputs, `push()` makes
each chunk available before the transform or flush callback completes.
When it returns false, the chunk was accepted. Stop producing and resume
from `_read(size)` (or the `read(size)` option) as the consumer drains
the queue. Call the completion callback once all output for that input
has been pushed. `readableLength` counts queued bytes or objects.
The high-water mark is advisory. A synchronous producer that ignores it
can still exhaust the heap.

`Duplex` provides independent readable and writable sides. Implement
`read(size)` and `write(chunk, encoding, done)` in the constructor options
or override `_read` and `_write`. Use `push(null)` for readable EOF.
By default a flowing reader can reach EOF while writes remain open.
With `allowHalfOpen: false`, EOF schedules `end()` on the next tick.
Use `finished(channel, {writable:false})` to wait for input alone or
`finished(channel, {readable:false})` to wait for output alone.
When using async iteration, choose
`channel.iterator({destroyOnReturn:false})` to retain the write side
after reading. Ordinary async iteration destroys an auto-destroying
channel on return. Synchronous filesystem APIs remain unavailable.

### HTTP, HTTPS and TLS

`node:http` and `node:https` expose `get`, `request` and `createServer`.
Requests and responses support `setHeader`, `appendHeader`, `setHeaders`
with a Map or Headers, `removeHeader`, `hasHeader`, `getHeader`,
`getHeaders`, `getHeaderNames` and `getRawHeaderNames`. Header lookup is
case insensitive. `getHeaders()` returns a shallow copy. Names retain their
spelling on the wire. Values accept printable ASCII and tabs.
`flushHeaders()` sends the header block early. The runtime manages
connection reuse and message framing, so it can add connection or length
fields after a call to `removeHeader`.

Incoming messages expose `rawHeaders` as alternating names and values and
`headersDistinct` as arrays keyed by lowercase name. In `headers`, cookies
join with a semicolon and each Set-Cookie value stays separate. Use
`response.headers.getSetCookie()` with Fetch. For chunked messages, declare
the Trailer header and call `addTrailers` before `end()`. Read `trailers`,
`rawTrailers` and `trailersDistinct` after the end event.

Incoming headers are limited to 16 KiB. The `upgrade` event hands the socket
and any bytes following the header to the listener, which takes over error
handling.
There is no HTTP/2 or automatic redirect handling
in `request` and `get`.

HTTP/1.1 servers over TCP or TLS reuse connections unless either side requests
closure. Pipelined requests run in order after the previous request body
and response writes finish. The parser holds at most one read of lookahead.
`maxRequestsPerSocket` defaults to 0 (unlimited) and the last permitted
response signals closure. Idle sockets expire after `keepAliveTimeout`
(5000 ms) plus `keepAliveTimeoutBuffer` (1000 ms). A zero keep-alive
timeout disables idle expiry. The header and request deadlines default
to 60 and 300 seconds respectively. A timeout closes the socket and emits
`clientError`. Use `closeIdleConnections()` for idle peers or
`closeAllConnections()` for all HTTP connections except upgraded sockets.

HTTP and HTTPS clients accept `{timeout:ms}` or `req.setTimeout(ms, callback)`
for socket inactivity after TCP connection. A timeout only notifies the
request. To cancel, destroy the request and handle its error. Each exchange
clears its timer before returning the socket to the agent.

Pass `{signal: controller.signal}` to `http.get`, `https.get` or
`request` to cancel during connection or response transfer. Listen for
`error` on the request. Cancellation reports `ABORT_ERR` with the original
signal reason in `error.cause`. A partial response emits `aborted` and
closes without `end`. A completed request releases its signal listener
before the agent can reuse the connection.

```js
import https from "node:https";
const req = https.get("https://localhost:8443/status", res => {
    res.on("data", chunk => console.log(chunk.length));
});
req.on("error", err => console.error(err.message));
req.setTimeout(5000, () => req.destroy(new Error("No progress for 5 seconds")));
```

Use `server.setTimeout(ms, callback)` to set the inactivity timeout on new
connections. Incoming messages and responses also support `setTimeout`.
The server closes an inactive socket if no request, response or server
listener handles the event. The separate header and request deadlines
still apply.

HTTP and HTTPS clients, including `fetch`, use separate pools called
`http.globalAgent` and `https.globalAgent`. Each keeps up to
four idle connections across all hosts for up to five seconds. An idle
socket does not keep a script running. Reuse requires a complete HTTP/1.1
response with a known end and a clean TCP stream. Requests are never
pipelined or automatically retried.

HTTPS separates sockets by host, port, TLS server name and custom CA.
Before reuse the credential worker checks the active CA bundle and CRL
against the handshake snapshot. A custom CA replaces the bundle check.
The CRL check still applies. If a file changes or cannot be checked, the
client starts a fresh handshake before sending the request. Check
`req.reusedSocket` in the response callback, after these checks finish.

Pass `agent: false` to `request` or `get` to disable reuse for either protocol.
A custom `new http.Agent({keepAlive:true, timeout:2000, maxFreeSockets:2})`
has its own idle pool. Use `https.Agent` for HTTPS. The limit applies
across the whole agent. Both `fifo` and `lifo` scheduling are supported
for idle sockets. Call `agent.destroy()` to close active and idle sockets.

Set `maxSockets` per origin and `maxTotalSockets` across the agent to
limit concurrent connections. Both default to `Infinity`. For example,
`new https.Agent({keepAlive:true,maxSockets:2,maxTotalSockets:4})`
allows two connections per origin and four overall, including idle ones.
Excess requests wait in `agent.requests` in arrival order per origin.
While waiting, `request.socket` is null and `write()` returns false.
Wait for `drain` before supplying more data or abort with a signal.
The limits bound sockets, so callers must also bound the number of queued
requests and the data retained by each. `agent.totalSocketCount` counts
active and idle connections.

```js
import https from "node:https";
https.get("https://localhost:8443/status", res => {
    console.log(res.statusCode);
    res.setEncoding("utf8");
    res.on("data", text => console.log(text));
}).on("error", err => console.error(err.code));
```

The global `WebSocket` client supports `ws://` and `wss://`. It shares the
TCP and TLS event loop and the HTTPS trust store. `ws` and `node:ws`
export the same client class as their default and named `WebSocket` export.

```js
const socket = new WebSocket(process.argv[2]);
socket.onopen = () => socket.send("hello");
socket.onmessage = event => {
    console.log(event.data);
    socket.close();
};
socket.onerror = event => console.error(event.message);
```

Incoming binary messages default to ArrayBuffer. Set `binaryType` to
`"uint8array"` for a byte view. Messages are assembled in memory with a
16 MiB payload limit and are subject to the VM budget. Monitor
`bufferedAmount` before queuing large sends. The client handles Ping
automatically. WebSocketServer, Blob and compression extensions are
unavailable.

`node:tls` provides `connect` and `createServer` using TLS 1.2. Set the clock
before connecting. Clients require a trusted chain, matching hostname and valid
dates. To connect by IP to a named service, set `servername` to the intended DNS
name. A per-connection `ca` PEM string replaces the default roots.

Keep these files under `/sd/tools/node/` on a trusted SD card.

| File | Use |
|---|---|
| `ca.pem` | Optional: roots for clients in place of the system's (`/sd/system/certs`). See [TLS files](modules/apps.md#preparing-tls-files). |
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

Each query runs tsgo from the SD card. Continue editing while it
loads. Only results for the matching document version and query position are
shown. Save before jumping to another file. The editor can see a bounded set
of neighboring TypeScript and JSX files. The shell compiler takes one entry and resolves its imports.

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
With CZ_NODE enabled, use `jsapp /sd/App.js` to launch the resulting bundle. Export a default function that returns the UI and call `redraw()`
after updating state. Arrows and Tab select a button, Enter or Space presses
it, and Esc closes the app. See `examples/node/Counter.tsx`. Row distributes
space evenly. Text accepts a 24-bit RGB color and a small (size up to 10)
or normal font. Use trusted scripts only. They have normal Node file and
network access.

In zcode, open a .js, .mjs, .ts, .tsx or .jsx file and choose **Ctrl+M → Run /
Preview** (F5). The preview uses your current edits. SD entries ending in .ts, .tsx or .jsx are bundled in memory. Use explicit
extensions for imports and save edits to dependencies before running.
Press Ctrl+Enter separately for TypeScript diagnostics. Output and errors appear over the
editor. Esc stops the run and returns to editing. HOME stops the run and
retains a dirty draft. Run again to start with fresh JS state. Preview code
can write files and use the network just like a shell script.

With Oxide enabled, save a .ts, .tsx or .jsx entry under `/sd/`
and choose **Ctrl+M → Build / CZC**. This checks or creates a cache alongside
the source (for example `Counter.tsx.oxc`) without running the app. It shows
elapsed time and byte sizes for the bundle, cache, index and type hints.
Ctrl+H and Ctrl+D use the partial index for type and local definition
lookups. The CZC label indicates an index hit. A changed draft, changed
dependency or missing symbol falls back to the TypeScript service.
F5 previews the current draft in Oxide.

While a GUI is running in Preview, press **I** and confirm the destination
to install the running code as `/sd/apps/Name/main.js`. The name comes from
the source filename. Replacing an existing app requires confirmation.
HOME returns to the launcher, which scans the SD card on entry. Select the
new tile and press Enter. Each launch starts a fresh VM.

From the shell, `jsinstall /sd/Counter.js` installs a new app and refuses
to overwrite an existing one. Only the single JS entry is installed. Use
self-contained apps or arrange dependencies separately relative to main.js.
The launcher lists up to 16 SD apps within its 32 total slots. Directory
names are limited to 48 UTF-8 bytes and main.js to 1 MiB. Installing a
preview leaves the editor file unchanged.

In the shell, use
`tsc demo.ts` to check a saved file or `tsc demo.ts demo.js` to create a new JS
file. Existing output files are protected. These are the supported arguments
of the CardputerOS command.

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
| System | `version`, `uname -a`, `uptime`, `free`, `ps` (`ps -p`: processes), `top`, `dmesg`, `hwinfo`, `vchiq [status|init|peek|open FOURCC]` (VideoCore channel), `mmal [version|probe|try NAME|pair A B FLAGS|post NAME DIR IDX|act NAME DIR IDX VERB|dbgact|dbgtun|svc HEX|req VER MIN|status|close]` (MMAL control plane over VCHIQ - the isp is not registered in the current firmware build and GPU tunnels are not answered there, so `probe` reports exactly what happened and exits non-zero until they work), `sdinfo`, `battery`, `power`, `cores`, `sched bench` (what switching and locks cost), `date`, `lcd`, `kbd`, `app list` / `app <id>` / `app quit <id>`, `elf` (apps from `/sd/apps`: `elf info FILE`, `elf scan`, `elf run ID`, `elf kill ID`), `panic` (the last crash; `panic reboot S`), `reboot`, `poweroff` |
| Camera, motion sensor | `camera` (info), `camera snap [FILE] [WxH] [gray] [Nfps]`, `camera stream [N] [WxH] [gray] [Nfps]`; `imu` (info), `imu read`, `imu watch [ms]` (Ctrl+C stops) |
| Infrared | `ir` (state), `ir recv [-r] [SECONDS]` (show what a remote control sends; `-r`: the durations), `ir send PROTOCOL ADDR CMD [N]`, `ir send FILE.ir [BUTTON [N]]` (no button: list them), `ir ac BRAND on\|off MODE TEMP FAN` (air conditioner, `ir ac daikin on cool 26 auto`), `ir test` (send and receive the reflection) |
| Jobs | `cmd &`, `jobs [-l]`, `fg [%n]`, `bg [%n]`, `kill %n`, `wait [%n]`, `disown [%n]`, `nohup cmd &`, `logs %n\|PID` (what a background job printed, last 16 KiB) |
| Apps | `app list`, `app <id>`, `app home`, `app quit ID`; apps on the card: `elf`, `elf perms`, `elf allow`, `elf scan` |
| Japanese readings | `yomi TEXT…` or `yomi -i FILE`: kana with accents by the reading model chibi-yomi (`/sd/system/models/chibi-yomi-int4.gguf`, or CHIMERA's copy); `-b` phonemes with pitch and timings, `-1` one core, `-f` 16-bit inputs ([nn](modules/nn.md)) |
| Speech | `say TEXT…` or `say -i FILE`: speaks Japanese text with the voice model chibi-tts (`/sd/system/models/chibi-tts-int4.gguf`) and the reading model above; `-v mio` another voice, `-s 120` speed in percent, `-o FILE.wav` into a file, `-b` readings and timings, `-n` no sound; Ctrl+C stops it ([nn](modules/nn.md#the-voice-chibi-tts)) |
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
Closing the Terminal app or the SSH session ends its jobs; `nohup cmd &` or `disown` keeps one going; `ps -p` finds
its number and `logs PID` shows what it printed.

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
| `power.sleep_s` | 60 | seconds before the display turns off (any key wakes it and is not typed). While ZClaw works on a request, this holds for the dimmed display too |
| `power.cores` | 4 | cores that heavy computations (Web pages, apps from the card, camera pictures, shrinking the HDMI desktop) may use, 1 to 4. One with the `powersave` policy or at 10 % battery and below, two when the chip is at 75 °C or hotter. A change takes effect within a minute; `cores` shows the state, `cores bench` the speed. With 1, `Worker`s of scripts wait until there are more again; compiling TypeScript takes a core all the same |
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
| `web.memory_mb` | 256 | memory the [Web](#web) app's renderer may use, 8-320 MB |
| `web.card_font` | 1 | 0: the [Web](#web) app draws with the built-in font even if there is a Japanese font on the card |
| `web.scripts` | 1 | 0: the [Web](#web) app runs no scripts of pages |
| `web.script_seconds` | 10 | how long such a script may compute without a pause, 1-60 |
| `web.script_mb` | 64 | memory for them, 4-128 MB |
| `web.script_core` | 1 | they compute on a processor core of their own while one is free; 0: always on the one of the system |
| `web.render_core` | 1 | the same for laying out and drawing the page |
| `web.images` | 1 | pictures near what the [Web](#web) app shows: 1 come by themselves, 0 only with the key I (less data) |
| `web.ask_kb` | 48 | how much text of a page the key A of the [Web](#web) app sends, 4-192 KB |
| `web.sharp` | 1 | on an HDMI monitor the [Web](#web) app draws at the monitor's full resolution; 0: coarser and faster |
| `web.layers` | 1 | on an HDMI monitor the display's hardware enlarges a WebGL picture that moves on a page that stands still; 0: it is painted into the page |
| `web.ahead` | 1 | while such a picture moves, the scripts compute the next frame before the last one is drawn; 0: they wait for it |
| `web.fonts` | 1 | fonts of pages in the [Web](#web) app: 0 none, 1 icons only, 2 all (slower, wider text) |
| `web.profile` | 0 | 1: the log says where the time of a page's scripts goes |
| `web.cache` | 2 | what the [Web](#web) app keeps of pages: 0 nothing, 1 while it is open, 2 also on the card |
| `web.cookies` | 2 | cookies of the [Web](#web) app: 0 none, 1 until it closes, 2 also on the card |
| `yomi.model` | (empty) | path of the reading model for `yomi` and the kernel's users; empty: `/sd/system/models/chibi-yomi-int4.gguf`, then `/sd/apps/data/chimera/chibi-yomi-int4.gguf` |
| `tts.model` | (empty) | path of the voice model for `say`; empty: `/sd/system/models/chibi-tts-int4.gguf` |
| `tts.voice` | (empty) | the voice of `say`: `yamato` or `mio`; empty: the model's first |
| `zclaw.voice` | (empty) | the voice that reads ZClaw replies aloud (ZClaw builds); empty: none; Settings > Home / ZClaw > *ZClawの読み上げ* |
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
| `font.cjk` | (empty) | a Japanese/Chinese/Korean `.ttf`/`.otf` you copied to `/sd/system/fonts` (by default the first non-DejaVu font there); for the HDMI desktop, and for all text in the [Web](#web) app |
| `font.cache_kb` | 2048 | memory for rendered glyphs |
| `mmal.fourcc` | unset | hex VCHIQ service name for the MMAL client; leave it unset for the standard lowercase `'mmal'`. Set it only if a firmware build registers a differently-named MMAL service |
| `mmal.version` / `mmal.min_version` | unset | ask for another MMAL protocol revision on OPEN (diagnostics; measured here: versions 15, 14 and 12 all answer the same way). Leave them unset unless investigating a firmware variant |
| `tailscale.enabled` | 0 | start the Tailscale client at boot; with 0 nothing runs at all - no thread, no socket, **zero idle wakeups/s** |
| `tailscale.authkey` | (empty) | authentication key for the tailnet. Its value is never printed or logged; `tailscale status` shows only `<set>` or `<empty>` |
| `tailscale.hostname` | cardputer-zero | name this device advertises inside the tailnet |
| `tailscale.derp_region` | 0 | DERP relay region: 0 = the nearest, or an id of `tailscale regions` (7 = Tokyo) |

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

## Tailscale

`tailscale status` prints the state (`disabled`, `disconnected`, `connecting`, `connected`), the
address in the tailnet if there is one, the peer count and the hostname. It never prints the auth
key - it shows `authkey=<set>` or `authkey=<empty>`. `tailscale up` starts an attempt for this boot,
`tailscale down` stops it, `tailscale peers` lists known peers and `tailscale ping <name>` measures a
round trip to one of them. A peer that cannot be reached directly within 5 seconds is reached through a DERP relay of
Tailscale: `tailscale regions` lists them with their response times and marks ours (the nearest one), and `tailscale relay on`
sends everything that way, to test it (`off` goes back). The transport is the vendored WireGuard + Noise code in
`third_party/microlink`; docs/modules/tailscale.md states what has been
proven on the device and what has not.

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

**Web.** Pages use the whole monitor, and the built-in screen only says what is shown ([Web](#web)).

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

## Video

H.264 (Annex-B, `.h264`) decodes on the VideoCore and the picture is converted
on the CPU.  In the shell:

```sh
h264 bench /sd/test_320x176.h264   # decode-only timing: frames, us/frame, fps
h264 play  /sd/clip.h264           # decode and show each frame on the panel
h264 hash  /sd/clip.h264           # CRC-32 of all decoded pictures
h264 info  /sd/clip.h264           # NAL census and access-unit split, no decode
```

The VideoCore writes the pictures straight into the memory the CPU reads. `cfg set video.zero_copy 0`
makes it send copies instead (slower), as does `copy` after the file name.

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

## Hardware 3D (V3D)

ELF apps requesting the `gpu` permission can use the [GL API](modules/webgl.md)
through `<cz/gl.h>`. Grant access to a trusted app with `elf allow ID gpu`.
Classic apps keep hardware drawing. Extended apps run graphics shaders in
process and can submit supported compute operations to the QPUs.

The VideoCore IV's V3D engine renders triangles directly (12 QPUs, tile binning, a hardware
24-bit Z-buffer).  Commands:

```sh
v3d waits                # last bin/render completion checks, sleeps and elapsed microseconds
v3d info                 # chip identification: version, slices, QPUs, TMUs, VPM size
v3d tri                  # one Gouraud triangle rendered by the GPU; prints pixel count and time
glcompat                # switch between recording and VBO draws and check pixel output
webgltest               # offscreen shader, texture, depth and link checks
webgltest arrays        # linked uniform and varying arrays, reflection and readback
webgltest materials     # distance-scaled point sprites and eight texture units
webgltest attachments   # combined depth/stencil and framebuffer copies
webgltest cube_map      # six cube faces, mip completeness and feedback
webgltest instances     # instanced arrays and elements, VAO state
webgltest coverage      # complementary masks, alpha and depth
webgltest queries       # object lifetime, state, shader source and bool uniforms
webgltest stride        # compare 150x110 and 152x110 cube lifetimes and heap integrity
webgltest resize        # 150x110 and 512x512, keeping GL objects and viewport
webgltest rgba          # transparent canvas, face culling and two draws
shcache stats           # CZ_FOX_BENCH, shader and native link cache usage
shcache clear           # clear both RAM tiers
shcache dump            # export /tmp/shcache.bin for tools/shcache.py
qpulab sweep            # CZ_LAB_SWEEP, 30 compute jobs with varying input and code size
v3dlab sweep            # also CZ_V3D_STALL_BENCH, 26 scenes at two phases and sizes
fxsweep 0 6000 > /tmp/fxlab.txt  # same flags, deterministic FX counters
statesweep > /tmp/state.txt      # five binary FX states in both orders
qalign 0                # CZ_LAB_SWEEP + CZ_QPU_REPLAY, set 0..7 leading NOPs for branching shaders
qfetch > /tmp/fetch.txt          # texture-free instruction footprint and branching paths
qoverlap > /tmp/overlap.txt      # instruction footprint, texture stride and TMU result spacing
qissue > /tmp/issue.txt          # SFU spacing, paths, branch targets and register mix
qfactor > /tmp/factor.txt        # texture stride, conditional branches and code placement
benchclock 250          # CZ_CLOCK_BENCH, temporary V3D hold, also accepts 300
benchclock status       # measured V3D, ARM, core, throttle flags and temperature
benchclock dynamic      # release the hold and resume CPU power policy
qclocklog start         # also CZ_V3D_STALL_BENCH, bracket captured CT1 draws
qclocklog dump > /tmp/clock.txt  # stop, print rows and free the log
qtrain                  # same flags, long fullscreen programs for QPU replay
qreplay start           # CZ_QPU_REPLAY only, record fullscreen code and uniforms in RAM
qreplay textures        # QRP2 adds texture dimensions, aliases and filter settings
qreplay dump            # stop and save /tmp/qreplay.bin for local performance analysis
shcache pack-on         # CZ_SHADER_PACK, enable built-in entries and clear RAM
shcache pack-off        # CZ_SHADER_PACK, disable built-in entries and clear RAM
foxbench clear           # CZ_FOX_BENCH only, clear the shared RAM shader cache and counters
foxbench [all|second] [reverse] # CZ_FOX_BENCH only, compare Spring River passes on hardware
catbench [scene|reverse] # CZ_AVATAR_CAT_BENCH only, compare ZClaw cat renderers on hardware
# Add CZ_V3D_STALL_BENCH to the corresponding diagnostic build for pass counters
catbench scene stalls    # use reverse instead of scene to run GL first
foxbench all reverse stalls  # omit reverse for direct first, or replace all with a start second
webgltest uniforms      # dynamic access to vertex vec4[128] and fragment vec4[16]
webgltest samplers      # sampler array indexing and partial rebinding
webgltest derivatives   # screen gradients in all four pixels of a quad
webgltest float         # half and single precision sampling beyond the unit interval
webgltest passes        # viewport, depth reload, source-over and texture framebuffer
webgltest texnative     # 300 KiB base image, six filters and cube faces
webgltest budget        # default and raised payload limits for a 512-pixel cube
webgltest es            # matrix attributes, uniform blocks and transform feedback
webgltest uint          # high-bit unsigned arithmetic, UBO inputs and bit casts
webgltest mrt           # time four colour targets with and without depth and blending
webgltest formats       # volume and array mip sampling with R8 and RG16F
webgltest storage       # texture storage, sampler objects and draw buffers
webgltest fast          # check automatic rectangle routing, texture edits and VBO ordering
webgltest sweep         # 36 offscreen rendering cases, timings in microseconds (see modules/webgl.md)
webgltest lines         # compare independent lines, strip and loop
webgltest wide          # compare instanced and per-vertex matrices
webgltest zs            # compare stencil, MSAA and retained sample masks
webgltest native        # compare CPU and QPU colour and depth, including gradients, uint, float textures and uniform indexing
webgltest cube          # 50 rotating frames with context teardown and memory checks
v3d gltest pipeline     # graphics and compute smoke test
v3d gltest              # a lit rotating cube through the TinyGL front end (OpenGL-style calls)
v3d dump                # registers, tile memory and the control-list bytes (for bring-up)
v3dlab list             # direct V3D experiments
v3dlab terrain 45        # show frame 45
v3dlab julia 0 180       # play 180 frames starting at 0
v3d clock                 # the clocks now: V3D 250 MHz at rest, 300 MHz (and the CPU 1 GHz) while it has much to draw
v3d perf on               # count V3D cycles, stalls and cache misses; draw, then `v3d perf`
v3d earlyz test           # experiment: drop hidden pixels before shading; compares pictures and times (on|off)
v3d pack off              # shaders with one operation per instruction, to compare (on, the default: packed)
v3d dmaloop 10            # 10 s of a spinning cube drawn and sent to the LCD by DMA alone
v3d dmaloop 6 time        # where a frame's time goes (empty: without the cube, overlap: draw and send at once)
tgl show /sd/gl/cube.c 10 # the same for a sketch whose vertices do not change (--fast: no frame limit)
tgl show /sd/gl/ink.c 5 --live  # any sketch frame by frame, as the preview shows it: frames a second and the CPU's time for one (--copy: through the frame buffer)
v3d panelcheck            # the V3D writing the LCD's byte order, checked against plain RGB565
```

Lines for `run.txt` of the app [V3D 3D Bench](#v3d-3d-bench):

```
run                # the benchmark, all six scenes
scene 5 40         # one frame of scene 5 at angle 40 on the screen
heavy 8 2 6 8      # scene 6 load, for the lines after it: spheres, samples/pixel, bounces, fog steps
stress 15000 30    # n lit particles (size/1000): CPU, bin and render time per frame
```

`v3d tri` also takes bring-up options (`ms`, `noz`, `min`, `sem`, `dfs`, `fl=<hex>`); normal use
needs none of them.  The output is blitted to the panel.

Run V3D Lab from a serial console with other V3D workloads stopped.
Choose a start frame from 0 to 359 and a count from 1 to 360. Defaults are
0 and 1. Each run prints mean build, submission and presentation times in
microseconds. See the [lab guide](modules/v3d-lab.md) for comparisons.
QEMU can list experiments but cannot render them.

## Standalone QPU experiments

Run `qpulab list` to see the 30 built-in jobs. Start with `qpulab vpmcopy`
and `qpulab vadd`. Use `qpulab all` to check all jobs once, with Ctrl+C
between jobs. Each compares 16 outputs with CPU results. Stop graphics
benchmarks first. A firmware timeout reserves the GPU until reboot.
QEMU supports the catalogue only. See [QPU Lab](modules/qpu-lab.md).

## V3D hardware profiler

Use a serial console. Choose one group per run. The GPU has 16 counters.
Repeat the same input with the other group for all 30 event sources.

~~~sh
v3d events
v3dlab profile core julia 0 60
v3dlab profile raster julia 0 60
qpulab profile core vpmcopy
qpulab profile core tmucopy
~~~

The graphics report sums completed frames. The compute report covers one
job at a time, including when running `qpulab profile core all`. Cache hit
rates use the summed counts. QEMU supports event discovery only. See the
[profiler guide](modules/v3d-profiler.md) for event IDs and timing limits.


## LCD recovery

If the built-in LCD fades or shows inverted colours after enabling an accessory,
run `lcd recover` over the USB console. It briefly blanks the panel and restores
the last buffered frame without restarting the OS or turning off EXT 5V.
If the screen is asleep, recovery waits for the next wake.

## Battery tips

* Keep WiFi and Bluetooth off when not needed (they are the biggest consumers after the display).
* Lower `display.brightness` and `power.sleep_s`.
* The CPU runs at 600 MHz when idle and sleeps between events; there is no background polling.
* An HDMI monitor keeps the HDMI output and the memory bus busy while it shows a picture: unplug it
  when you do not need it (the output is off without a cable), or use `wm.lowres=1`.
