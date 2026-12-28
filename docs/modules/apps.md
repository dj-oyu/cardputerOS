# apps: Launcher, Settings, Files, System, Camera, Level (apps/launcher, settings, files, about, camera, level)

Owner: apps agent. Paths: `apps/launcher/**`, `apps/settings/**`, `apps/files/**`, `apps/about/**`,
`tests/host/apps/**`.

| App id | Title | What it does |
|---|---|---|
| `launcher` | Home | Hidden app, started by the UI manager. Big clock (with *Show seconds* the seconds are small, right of the minutes on the baseline; in 12-hour mode AM/PM sits above them), weekday and date, network line (WiFi bars + SSID + IP; *Wired LAN* + IP with a network icon while the default route is wired, `ak_net_wired`; when the line is too long the label is shortened — the SSID with "..", *Wired LAN* to *Wired* — never the address), battery line, and a carousel of every non-hidden app, the ELF apps of `/sd/apps` included (it calls `cz_elfapp_scan()` each time it starts and rebuilds the carousel when `cz_app_generation()` changes; see [elf.md](elf.md)). The clock is redrawn on the wall-clock minute, or just the seconds on every wall-clock second (`ak_ms_to_next`). |
| `settings` | Settings | Display, WiFi, Bluetooth, Sound, Keyboard, Terminal, SSH server, Power & battery, Date & time, Storage, Software update, App permissions, About. ZClaw kernels add Home / ZClaw with the inference servers (`st_infer.c`: one file each in `/sd/zclaw/servers`; their format, addresses and the known services: `infer_cfg.c`). |
| `czgit` | czgit | [Local version control and imported Git history](#czgit). |
| `zclaw` | Sora | Optional Japanese chat and app creation, opened with Tab from the two-pane launcher. |
| `files` | Files | `/sd` browser: text and hex viewer, play audio, copy, cut, paste, rename, delete, new folder, info. |
| `about` | System | Live monitor: CPU load (idle-time delta), clock and temperature, memory, battery, uptime, threads (CPU %, stack). |
| `camera` | Camera | `apps/camera`. Full screen, black, laid out like a camera's display. On the left, the viewfinder: the 320x240 preview scaled to 212x159 at 15 fps, with an fps label, focus marks, an optional rule-of-thirds grid and an exposure band (shutter speed, ISO, AUTO). The fps label briefly shows "Saved IMG_0001.bmp", "No photos yet" or a save error instead. The right column has the clock and battery, the photo size (WxH, megapixels, three dots), a shutter button (red while saving), and the last photo's thumbnail with the photo count and file name. Enter or Space takes a photo (`cz_camera_capture` at the chosen size, `/sd/DCIM/IMG_NNNN.bmp`); Tab cycles full / half / quarter size (`camera.photo_size`); G toggles the grid; V opens the photo viewer: full screen, with the name and position on top and the size and file size below (24-bit and RGB565 BMP, scaled; Left/Right, D or Delete with confirmation). In the viewfinder every key acts once per press (a held V must not toggle the viewer, which closes and opens the camera each time); in the viewer only the browse keys repeat. V with no photos shows "No photos yet" and leaves the camera running. The camera is closed while the viewer is open, while the display sleeps and on exit. `.available = cz_camera_present`: hidden on the Cardputer Zero Lite, and `app camera` shows "No camera" there. |
| `level` | Level | `apps/level`. Reads the IMU at 20 Hz (`cz_imu_*`, no other timer). Three views, Tab / Left / Right: **Level** (a bubble in a ring; 30° tilt reaches the rim; "Level" within 1°; Enter stores the current position as zero, R resets), **Compass** (rotating dial, heading and cardinal, field strength, calibration state; Enter calibrates (not C, which is the right arrow there): up to 20 s of turning, the centre of a sphere fitted to the readings becomes `imu.mag_offset`), **Data** (accel / gyro / field / temperature and a 150-sample accelerometer graph). Movement counts as activity, so the display does not dim while the device is handled. `.available = cz_imu_present`: hidden on the Lite, "No motion sensor" there, and a clear message when the BMI270 configuration file is missing. |
| `recorder` | Recorder | `apps/recorder`. A list: *New recording*, the microphone (`recorder.source`) and its gain, then the files of `/sd/recordings`, newest first (at most 40). Enter records with the time and a level graph, Enter again saves; Enter on a file plays it with the player, D deletes it. Esc, HOME or leaving the app finishes the file, so the microphone never stays on unseen. |
| `remote` | Remote | `apps/remote`. An infrared remote control: presets for air conditioners (one screen, [ir.md](ir.md#air-conditioners)) and learned remotes: the list of `/sd/remotes/*.ir`, then the key pad of one: the 7 x 4 keys in the middle of the keyboard, where its rows are in line (by key code, so with text input on: F/Z/X/C are not arrows), a press sends (held: repeats, `cz_ir_send` with a callback that waits for the key's release; another key pressed meanwhile is sent next), a free key learns. Tab opens the button list: Enter sends, N / R learn, E renames, K changes the key, D deletes; every change is saved at once. The learning screen has the receiver on (30 s at most), shows the waveform and the protocol, and T sends the signal before it is kept. See [ir.md](ir.md). |

## JavaScript on SD

The JavaScript and TypeScript profiles (`-D CZ_NODE` or `-D CZ_TYPESCRIPT`)
select tsgo, esbuild and QuickJS Oxide together. The base OS remains opt-in.
Use a separate build directory. The SD image builder verifies the bundled
toolchain against the digest in the kernel. The update packager includes the matching
compiler from the same build directory.
See [Oxide setup and tests](../../lib/oxide/SHELL.md).

Use the [TamaGo dependencies](../../lib/tamago/README.md) for tsgo and esbuild.
The native helpers read memchr and zlib from `build/ts` or `CZ_TS_DEPS`.
`tools/node_native.py` checks the archive digests before extracting them.

```sh
git submodule update --init -- third_party/quickjs-oxide
mkdir -p build/ts
curl -fL https://zlib.net/zlib-1.4.tar.gz -o build/ts/zlib.tar.gz
curl -fL https://static.crates.io/crates/memchr/memchr-2.8.3.crate -o build/ts/memchr.crate
python3 tools/build.py --oxide -B build/ox -j3 -D CZ_ZCODE -D CZ_IME_SKK -D CZ_CZGITFS
```

The deployed SDK is part of the SD compiler. Rebuild it after changing
`lib/node/sd` and deploy it with the matching kernel.

Each invocation owns its JS globals, module cache, heap budget
and timer registry. These give independent lifetimes within a shared address
space. A background process runs the VM directly on its 1 MiB stack. A
foreground shell with a small stack starts a VM thread and waits for it.
Promise jobs and nextTick callbacks run on the VM thread. They have no
OS threads of their own. With sockets active, that thread waits on a semaphore shared by the tty,
DNS completions and socket readiness, bounded by the next monotonic timer.
For a background shell job, process signals post the same semaphore. The
VM checks the pending stop flag after coalescing notifications and
again on wakeup. It unregisters the semaphore before tearing down the VM.
This lets `kill %1` stop an idle listener without a polling timer.
Each turn dispatches at most one ready endpoint or timer before a Promise
checkpoint. Up to 32 network handles share a VM. There is no thread per socket.
TCP sockets set a per-VM bit before posting the shared semaphore. On the
cooperative network core the VM consumes the mask without yielding. The
dispatcher adds local writes, resume, end and TLS setup completions to the
same rotation, dropping idle sockets until their next notification. A
listener blocked by a full handle table retries when a slot is released.
DNS and UDP retain the shared wakeup path.
Timer handles live in a binary heap ordered by monotonic deadline and
insertion order. The dispatcher reads the first deadline and referenced
handle count without scanning the heap. Numeric cancellation IDs are
indexed only after conversion. Socket progress refreshes the existing
unreferenced handle in place. Readiness checks that transfer no bytes
do not extend it. HTTP detaches each exchange's timeout listeners on release.
Keep-alive sockets keep their parser listeners across requests. Only the
active exchange owns the header, body and completion callbacks. Idle data
invalidates a pooled client connection. The server arms the earlier of the
header and request deadlines, then uses the remaining request time for a
body. The VM still passes a single next deadline to the OS.
The VM counts open and unreferenced endpoints separately. Idle HTTP
clients use the same unref operation as other sockets and regain a
reference on checkout. VM teardown closes every endpoint regardless
of its reference state.
UDP binds share the TCP and DNS handle table. The lwIP receive callback
queues a pbuf and signals the VM semaphore. The VM reads one datagram per
turn into an allocation sized to the packet and transfers it to Oxide.
The native queue drops arrivals beyond 32 pending datagrams per socket.
An empty datagram produces a zero-length Buffer. An empty queue lets the
VM sleep until the next notification.

Synchronous file calls run inline until the first asynchronous file request.
That request starts a worker at the VM thread's priority and hands it the
existing handle table, including cursors and staged writes. All later requests
share the FIFO to preserve order. A VM that never starts the worker closes
its own handles and discards unpublished stages at exit. The worker handles up to
64 outstanding jobs in FIFO order. The VM snapshots input bytes and paths,
charges native jobs and buffers to its backing budget, and settles Promises
on its own thread. File completions share the wake semaphore and alternate
with ready network endpoints and timers. Shutdown cancels queued work and
joins the worker before freeing the VM. File operations use the shared VFS.
For streaming request bodies, HTTP frames each view as a chunk of up to
16 KiB. Fetch waits for drain or a queued socket callback before asking
for another view. EOF writes the final chunk. A failed source tears down
the request without an end marker.
Fetch pauses socket reads at 32 KiB or 64 queued chunks, allowing the current
socket read to finish. Draining the queue resumes reads. A streaming write
coalesces bytes into 16 KiB blocks with one outstanding write per download.
Each VM has eight writer slots, eight file reader slots and eight directory
slots. The worker packs directory entries as type bytes and NUL-terminated
names. The VM creates Dirent objects without per-entry stat requests.
Directory reads and close operations are serialized per handle, and the
worker closes abandoned cursors on shutdown. A file reader
requests one chunk at a time. The VM copies each result before releasing
the worker's buffer. Close requests share the worker FIFO so they cannot
overtake a pending read. Shutdown closes remaining readers and discards
unpublished files. HTTP framing and checksum validation must both finish
before a streaming file is published.
The JS write queue signals backpressure at 16 KiB and retains partial
writes until send space returns. Network buffers live outside VM accounting.

`EventTarget` supports function and object listeners, one-shot delivery and
cancelable events. There is no DOM tree or capture phase. `AbortSignal` uses
the same dispatcher. A timeout signal arms a timer while it has abort
listeners and checks its deadline on access. Removing the last listener
lets the event loop exit without waiting for the deadline.

`fs.openAsBlob` stores a resolved path, range and reader stat signature.
An idle Blob holds no file slot. Each stream opens a worker reader for
the active range, checks its size, modification time and `change_tag`,
and closes it on completion, error or cancellation. FAT uses the first
cluster as a replacement hint and locks out writers during the read.
RAM files use a revision counter checked again after each block.
The tag is internal and can repeat. It provides no snapshot guarantee.

Oxide scans Latin-1 JSON strings directly in its AArch64 NEON module.
The allocation-free WebSocket header writer and masking loop are shared
with the Linux build via its canonical file `crates/cz-net/src/ws_wire.rs`.
The HTTP scanner also shares `scan_newline` and `peek_line_len` from
`crates/cz-hal/src/http.rs`. A complete CRLF head with up to 32 fields in
one read uses bounded byte ranges. Partial heads and larger field counts
use the incremental parser. Both paths enforce the same cumulative byte
limit, header names, duplicates and framing rules. Neither retains pointers
into an incoming view.
Run `python3 tools/sync_node_core.py /path/to/cardputer-zero-llrt` to check
the local snapshot, or add `--update` to refresh it. Builds work offline
from the snapshot. Check both targets after changes. Keep I/O, allocation,
VM ownership and wakeups in the respective hosts.

The private fetch body cursor consumes queued bytes directly, returns
null at EOF and waits for input or decoding when needed. An exposed Web
stream keeps its reader, tee and cancellation semantics. The tests/oxide/compat.py
suite runs `node_iterators.mjs` for queued calls, reentry, async context
and closing, and `node_response.mjs` for single consumption, file-like
bodies, cloned responses and errors.

Buffer search uses the no_std memchr crate (Unlicense option). The VM
borrows both byte views during each native call. String needles are encoded
once. Each window covers 64 KiB of candidate starts or the needle length,
whichever is larger. Windows overlap by one less than the needle length
to retain matches across boundaries. The kernel gets a yield between
windows. A synchronous search still occupies the calling JS thread.

The Oxide heap and native I/O buffers have separate limits. Each defaults
to half the free heap at launch and is capped by `--memory-limit-mib` when
specified. Other native allocations are outside these limits.
Use `CZ_OXIDE_METRICS` for VM and I/O teardown counters.

### Preparing TLS files

Clients trust the system's list, `/sd/system/certs` ([tls.md](tls.md)), which `tools/mkimage.py` puts on the card. A
`/sd/tools/node/ca.pem` replaces it for `node`: PEM certificates, every one of which must be a usable root. If that file is
damaged, nothing is trusted. Kept connections notice a changed `ca.pem`, but not a changed system list. Keep private keys out of Git. The tests need Python `cryptography` on the build host.

Run the `rotation` case from `tests/oxide/compat.py` on a disposable card to verify certificate and CRL
replacement. The fixture generates its own credentials.

One cooperative loader per running VM services pending credential reads.
It signals the same semaphore as TCP. The VM performs one handshake step
per turn and waits for readiness on WANT_READ or WANT_WRITE. Unchanged
default roots share a parsed store keyed by SHA-256. Old references survive
until their connections close. HTTPS checkout queues a digest comparison
on the same loader with a 4 KiB scratch buffer. The socket waits before
flushing any queued writes. Pending TLS records or unread TCP data exclude
reuse. The TLS integration test changes CA and CRL files with idle sockets
in the pool and checks the server's request count.
TLS and file allocations use the native heap
outside the JS limit. The SD scripts and the card are trusted.

## TypeScript on SD

`tsc /sd/main.ts` checks a source file. An optional second argument
selects a new output path for the JavaScript bundle. The editor sends
unsaved source directly to tsgo. Both paths use the same SD toolchain.
The entry limit for TypeScript is 128 KiB.

### Native JSX applications

The SD compiler and editor share the `UI.createElement` and `UI.Fragment`
factories and component signatures from `ui.d.ts`. JSX emits without a React
dependency. Run the bundle with `jsapp /sd/App.js`.
A separate OS process owns the VM and its callbacks. The default export
renders a bounded tree (96 widgets, depth 16, 127 UTF-8 bytes per label).
A frame swap publishes native data to the foreground thread. Keys wake the same semaphore as sockets.
Only the foreground app draws, using an RGB565 target shared by the glyph
renderer and a temporary ShapoGFX wrap. Release the wrap before freeing its
pixels.

Run / Preview takes a snapshot of the active Rope. Esc stops the current
VM. Install stores the running bundle. Existing ES module apps are bundled
in memory when launched, preserving their installed source.

### CZC in the editor (optional, QEMU and hardware)

```sh
timeout -k 5 300 python3 tests/integration/zcode_czc.py -B build/ox
timeout -k 5 150 python3 tests/integration/zcode_inlays.py -B build/ox
```

Build / CZC uses the preview process lifetime, with no JS execution. Its
worker produces [CZC1](../../lib/oxide/CZC.md) in the Go arena.
Core 0 verifies the manifest against the entry snapshot and SD before
staging the cache. Each hover or definition lookup runs on the existing
checker thread, validates the cache again and releases it before returning.
The compiler uses the shared Node and UI declarations. Cache files use
the `.oxc` extension. The SD image builder places the compiler at
`/sd/oxide/probe-a.bin`. Updates select the matching A/B compiler on QEMU and hardware.

Ctrl+M → Settings → Inlay hints saves one of four values in `zcode.inlays`.
Off (default) skips the index request. Inline adds gray type text to layout
only. Dotted + card underlines the identifier and shows a card when the
caret enters it. Line end + card uses available space at the right and opens
the card only for a type that did not fit. Ctrl+H still works in every mode.

Build / CZC creates the index for a saved SD file. The existing checker reads
and validates it once per snapshot on open, mode selection or build. Cursor
movement uses the resulting declaration list. Edits invalidate that list,
and undo to the saved version allows another lookup. Rebuild after changing
an imported file externally. There is no file watcher. CZC1 supplies spans
and types, so automatic hints cover simple unannotated const, let and var
bindings with initializers. Cache misses do not start the TS service.

Hardware [run 51](../HW_BRINGUP.md) covers a TypeScript entry with a JS
dependency, cache reuse, hover and local definition lookup. The build panel
shows the increase in system heap usage at its peak during cz_czc_build.
The checker logs the equivalent window around cz_zcode_check. Both exclude
existing allocations and UI latency. Concurrent allocations can affect the
reading. A fresh build reserves the entire Go arena. The arena_high log
includes the compiler image and measures the program break, not live objects.

## Shared SKK input (optional, QEMU)

Install the Rust `aarch64-unknown-none` target. The standalone build uses
`rustc` directly and requires no editor dependencies. To try it with a
local EUC-JP dictionary, place the packed file at `/sd/zcode.skk` on the
virtual card. The integration test creates its own card and can also run
without `--dictionary` using a small fixture.

With one argument, the packer downloads the pinned Debian skkdic 20230109
source archive on first use, verifies SHA-256 and caches only SKK-JISYO.L
beside the output. Existing files are reused offline. Pass a local source
before the destination to use another dictionary.

```sh
python3 tools/build.py -B build/skk -j2 --strict -D CZ_IME_SKK
python3 apps/zcode/skk_pack.py build/skk/zcode.skk
python3 tests/integration/skk.py -B build/skk --ssh --dictionary build/skk/zcode.skk
```

To include the editor, add `-D CZ_IME_SKK` to the zcode build below and run
`python3 tests/integration/skk.py -B build/zcode --ssh --editor --dictionary build/zcode/zcode.skk`.
The SSH test connects to the same guest over loopback. See the
[keyboard controls and password precautions](../USAGE.md#shared-skk-input).

The combined build links one copy of the Rust engine in `gui/ime`.
Each input context owns its reading and candidate selection. Lookups share
the dictionary on disk and read one 4 KiB page at a time. The editor document
can still use SKK with just `CZ_ZCODE`. Other apps opt in through
`cz_ui_input` or the terminal pair `cz_term_create_text` and `cz_term_text_key`.
Terminal and SSH Client use the taller bitmap font with Japanese fallback
and fewer visible rows. Raw keyboard consumers keep their own input handling.

## zcode (optional, QEMU)

The `apps/zcode` module uses the existing build generator to compile a freestanding
Rust editor with `alloc` and the OS heap. The C entry point owns UI events and VFS
operations. Without `-D CZ_ZCODE` the generator skips Rust and the app is absent.
Use a separate build directory for this variant.

Both builds use the same offline dependencies. Place the original crates.io
archives `ropey-1.6.1.crate`, `smallvec-1.16.5.crate` and `str_indices-0.4.4.crate`
in `tools/cache/` if they are absent from the Cargo registry cache.
`apps/zcode/rope_build.py` verifies SHA-256 before copying sources and licenses to
the build directory. It redirects Ropey's standard library imports to core and
alloc and excludes its two std::io methods. No registry files are changed.

```sh
rustup target add aarch64-unknown-none
python3 tools/build.py -B build/zcode -j3 --strict -D CZ_ZCODE
sh tests/host/zcode/run.sh
python3 tests/integration/zcode_smoke.py -B build/zcode
python3 tests/integration/zcode_files.py -B build/zcode
python3 tests/integration/zcode_large.py -B build/zcode
python3 tests/integration/zcode_ime.py -B build/zcode
```

The smoke test uses a temporary FAT image, saves screenshots in
`build/zcode/editor-shots` and checks the document bytes with mtools.
The file test checks nested folders, search and BOM/CRLF preservation.
The large document test verifies a 1 MiB round trip and checks that an oversized
file remains intact. Screenshots go to `build/zcode/large-shots`.
The IME test creates a one-entry test dictionary unless given a local pack.

The editor stores UTF-8 byte positions and uses Ropey for line and character
lookups. Undo, redo and the saved version share tree nodes. The history budget
charges the larger of removed and inserted bytes per edit plus 8 KiB per group
for copied nodes. This estimates retention and does not cap the process heap.
The renderer borrows contiguous slices and uses a reusable string for windows
spanning multiple leaves. Row, glyph and label storage belongs to the foreground
session. After 32 consecutive frames of at most 1024 glyphs, a glyph capacity
above 2048 is reduced to 1024. HOME releases the entire rendering workspace.
Markdown fence state is cached every 128 lines.

Opening a document still waits for I/O. The decoder normalizes CRLF in place
and carries incomplete UTF-8 sequences into the next read. It appends decoded
chunks directly to a RopeBuilder. Saving runs on a cooperative worker that
reuses a single buffer of at most 32 KiB for checking the existing file and
streaming the replacement. The worker owns the path, format
and Rope snapshots. It publishes a result to the draft's mailbox and requests
a redraw if zcode is in the foreground. The editor blocks on UI events without
a polling timer. Only a successful write advances the saved version.

To exercise typing during writes, completion without a keypress, queued saves
and HOME, run the delayed writer test on a separate kernel. The test option
adds a 1.5 second sleep before each write.

```sh
ZCODE_TEST_SLOW_SAVE=1 python3 tools/build.py -B build/zcode-slow -j3 --strict -D CZ_ZCODE
python3 tests/integration/zcode_async.py -B build/zcode-slow
```

For a QEMU microbenchmark, set `ZCODE_BENCH=1` during the kernel build.
Each editor launch then logs guest microseconds for 32 separate one-byte
insertions at the start of a 1,048,512-byte document and 32 undo operations.
Heap delta is the system heap change after the inserts. Timing excludes
rendering, startup and file I/O. Unset the variable and rebuild for normal use.

To check heap usage, run the large document test with the Rust allocator
counters enabled. Keep the same font pack for comparisons.

```sh
ZCODE_HEAP_PROFILE=1 python3 tools/build.py -B build/zcode-heap -j3 --strict -D CZ_ZCODE
python3 tests/integration/zcode_large.py -B build/zcode-heap >build/zcode-heap/heap.log 2>&1
python3 tests/integration/zcode_heap.py build/zcode-heap/heap.log
```

The checker accepts `--baseline OLD.log`. It checks 32 redraws of the same
source view after warm-up, plus transient memory on open and save. The peak
delta counts Rust payload bytes above the start of each interval, including
any concurrent Rust activity. TLSF headers, alignment padding, C allocations
and thread stacks are excluded. Guest timing includes scheduling and I/O.

To take a preview screenshot in the headless emulator, use a fresh virtual card.

```sh
python3 tools/mkimage.py --emu --no-music --no-firmware -B build/zcode
python3 tools/emu/czrun.py -k build/zcode/kernel8.img --sd build/zcode/sd.img \
    --run 'wait boot complete; sleep 1; serial app zcode\n; sleep 1; shot build/zcode/preview.png'
```

The editor uses OS bitmap fonts by default. For local comparison with the Linux
editor, use its checkout, cached Cargo dependencies, DejaVu Sans Mono and Noto
Sans CJK Regular. The host helper reads the same character list as the OS Japanese
font and packs six styles as 4-bit coverage masks. Keep generated font data and
the resulting test kernel local. Rebuild the pack when changing fonts.

```sh
python3 apps/zcode/fontpack.py /path/to/cardputer-zero-apps/zcode build/zcode/font.bin
ZCODE_FONT=build/zcode/font.bin python3 tools/build.py -B build/zcode -j3 --strict -D CZ_ZCODE
python3 tests/integration/zcode_fonts.py -B build/zcode
```

With this pack, zcode's Settings page stores the editor-only choice in
`zcode.font_aa`. Smooth uses the atlas. Bitmap draws the OS 6×8 and Japanese
12×13 bitmaps at native resolution in 13-pixel rows, including the samples
and editor labels. Both measurement and painting use the selected font.

For Japanese conversion, prepare an optional local dictionary from an EUC-JP
SKK file. Keep the generated dictionary and card outside version control. The
packer sorts literal okuri-nasi and okuri-ari readings into 4 KiB pages. Dictionary expressions
are skipped. Conversion reads selected pages by binary search on Space.

```sh
python3 apps/zcode/skk_pack.py build/zcode/zcode.skk
python3 tests/integration/zcode_ime.py -B build/zcode --dictionary build/zcode/zcode.skk
python3 tools/mkimage.py --emu --no-firmware --no-music -B build/zcode \
    --extra build/zcode/zcode.skk=zcode.skk -o build/zcode/zcode-jp.img
```

For a `.c` document, F5, Ctrl+Enter, Ctrl+Space and Ctrl+H go to the TinyGL compiler and preview in
[lib/tgl](tgl.md) (`sketch.rs`, `sketch.c`). The preview runs modally on the editor's thread. Run
`python3 tests/integration/zcode_tinygl.py -B build/zcode`.

This milestone uses a bounded UTF-8 buffer with snapshot history and a line-based
Markdown subset. It redraws on events and blocks on the UI queue while idle.
Layout yields during long scans. The save worker writes a snapshot.
It checks for external changes before saving. New files use exclusive creation.
On /sd, updates sync a temporary file and move the previous file aside before installing
the new one. This is not power-loss atomic.
See [controls and limits](../USAGE.md#zcode-optional-emulator-build).

### Editing a czgitfs worktree

With `CZ_ZCLAW`, Home and zcode share a local file path with Sora. Ctrl+L in
zcode requires a saved buffer. Ctrl+K in Sora calls the same foreground
`czgit_ui_file` dialog for the saved version. A single auto-reaped process
owns each request and its own Node VM and virtual tty. The Canvas VM and SKK
context belong to the foreground view and close on Tab. Only a draft, latest
reply, path and status survive in RAM. Finishing a request wakes Home
without switching apps. The other app keeps its display and input.
Home reads one 188×130 sky and two 88×78 poses from the SD atlas on demand.
After a short pose change it returns to the existing clock and status deadlines.
A text longer than the bubble scrolls up line by line, once (repeatedly while Sora
works), then rests at the top without a timer. Page Up / Page Down scroll it by hand.
Home sends only the part that changed (`update_panel`): the text area (83×44), the clock,
the status card or the pose. A change of Sora's state or of the sky sends the whole panel.
News from Sora arrives as one tick (`cz_ui_request_tick`), not as a redraw of the screen.
The bubble uses the OS font: the fonts bundled with ShapoGFX are ASCII only.
See [build and test instructions](../../examples/zclaw/README.md).

Home uses the native ShapoGFX rig bridge and shared Canvas sprite sampler.
The launcher loads the matching texture atlas once on entry. Local bone
keys, attachment pivots and paint order come from the Chibi puppet exporter.
The agent publishes activity summaries to a two-entry RAM ring after the
approval gate. Home caches three 96×13 one-bit masks in a separate ring.
The outgoing line survives only as pixels while the two new rows slide up.
The launcher never polls history, parses tool JSON or opens a JS VM.
Update the firmware, home.bin and agent.mjs together.
The persisted `zclaw.skin` number selects B1, A2, A3, B3, C1, C4 or D3 in
that order. The native Home widget and the chat_ui.js view share this selection.
The alternative Home characters share the ShapoGFX rig bridge. A2 downsamples
the four chat sprites for its head, ears, forearm and paws into the Home atlas
on entry. Cards missing those layers retain the primitive fox. The six bones
control the torso, head, ears and paws. The elbow stays behind the terminal. Chat loads
only the chosen character's textures. D3 projects vertices in software in chat.
Home draws D3's smiling opera mask with ShapoGFX strokes on the miniature rig.
The tiled room shares the Home sky cache. Only the 80 × 10 reflection below
the mask is recomputed during animation, within the character redraw area.

A3 shares the Canvas sprite mesh rasterizer in `include/cz/mesh.h`. The
ShapoGFX rig supplies one bell bone and three paired roots. Each strand
bends independently along the two remaining mesh segments. A
clipped raster pass paints the six 1 × 3 strips behind an 8 × 6 bell
directly into the Home framebuffer. A2 and A3 share the atlas loader.

B3 uses four Home rig bones for the shirt, head and hands. The thinking
pose targets the lens rim with the right fingertips and raises the frame
without moving the eyes. The paper tint follows the same time periods as
chat. The ear redraw starts immediately below the system meters.
See [the character design notes](../../examples/zclaw/avatar/art-direction.md).

Build with `-D CZ_ZCODE -D CZ_CZGITFS`. The editor calls the kernel service directly.
The app czgit provides the shell commands to create or attach worktrees.
From the shell, run `czgit checkout main radio` on an initialized repository.
Ctrl+O offers /wt/ alongside the SD folders. Each worktree appears with its
branch. From an SD document Ctrl+K opens the worktree picker directly. In Save As,
use an absolute name like `/wt/radio/src/app.js`. Relative names still go to /sd.
The parent directory must exist. The czgitfs file limit is 256 KiB.

In a saved worktree file, Ctrl+K or Ctrl+M → czgit opens the current file's actions.
Use diff for working vs staged, diff --cached for staged vs HEAD, add to stage
the saved version and restore --staged to unstage it. Scroll with Up/Down and
return with Left or Esc. In czgit, Ctrl+K on a worktree file row opens the
same menu. The file must still exist. A clean file has no actions.

For a staged file choose commit. Both apps call the same dialog in
`services/czgit/ui.c`, including the commit action on the czgit worktree screen.
The prompt shows the branch and count. Committing includes **all staged paths**
on that branch, leaving unstaged edits alone. Confirmation checks the branch tip
and the full index again, including staged deletions. A stale request is rejected.
Saving never stages or commits automatically.

Build with `-D CZ_IME_SKK` and install the packed dictionary at `/sd/zcode.skk`
for Japanese conversion in the dialog. Use Ctrl+J or Henkan to start SKK,
Space to convert, Enter to accept a candidate, then Enter to review the
message. Esc cancels the dialog when no composition is pending.

The ordinary save worker streams through a private VFS stage on /wt. No .tmp or
.bak siblings are created there. If a file changes externally, reopen it or
save the draft under another name. The service checks the branch tip, index and
working version again before applying a menu operation. The SD picker and
ordinary SD save procedure also work without czgitfs.

```sh
python3 tools/build.py -B build/zgit --strict -D CZ_ZCODE -D CZ_CZGITFS -D CZ_NODE -D CZ_IME_SKK
python3 tests/integration/zcode_czgit.py -B build/zgit
python3 tests/integration/czgit_commit_ui.py -B build/zgit
```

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
* `test_infer` (same script): the parser, writer and address rules of `infer_cfg.c`.
* `node tests/integration/zclaw_inference.mjs`: `examples/zclaw/inference.mjs` on a PC: OpenAI Responses against servers with and without a memory, Anthropic message threads, Gemini interactions, Chat Completions.
* `python3 tests/integration/zclaw_voice.py -B build/zclaw`: Sora reads replies aloud; Esc stops the voice, a waiting request, and only then leaves.
* `python3 tests/integration/zclaw_infer.py -B build/zclaw`: the settings pages (add, test, switch, delete, 45 servers, the file of older versions) and chats over Responses, Messages, Interactions and the webhook in QEMU.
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

## czgit

Part of the kernel (`apps/czgit`, `services/czgit`; `tools/build.py` adds `-D CZ_CZGIT`). Its tests:

~~~sh
OUT=build/czgit
python3 tools/build.py -B "$OUT" --strict
python3 tests/integration/czgit.py -B "$OUT"
python3 tests/integration/czgit_write.py -B "$OUT"
python3 tests/integration/czgit_index.py -B "$OUT"
python3 tests/integration/czgit_context.py -B "$OUT"
python3 tests/integration/czgit_history.py -B "$OUT"
python3 tests/integration/czgit_gc.py -B "$OUT"
python3 tests/integration/czgit_replay.py -B "$OUT"
python3 tests/integration/czgit_merge.py -B "$OUT"
python3 tests/integration/czgit_resolve.py -B "$OUT"
python3 tests/integration/czgit_rebase.py -B "$OUT"
python3 tests/integration/czgit_interactive.py -B "$OUT"
python3 tests/integration/czgit_merges.py -B "$OUT"
python3 tests/integration/czgit_edit_merges.py -B "$OUT"
python3 tests/integration/czgit_commands.py -B "$OUT"
sh tests/host/czgit/run.sh
python3 tests/integration/run_all.py -B "$OUT" --artifacts "$OUT/test-artifacts" -k czgit
~~~

Shell and UI reach SQLite through the port `czgit` and its one worker thread.

### Local history

`git init` without a name makes the local store, `git init NAME` or リポジトリを新規作成 in the app a repository
of its own (see Repositories). Both start with an empty main commit. Open a branch to commit a file under
`/sd` or fork its tip. In history, choose a commit and then a second one
to generate a patch. The header shows their order. Right/Enter reverses it.

Example shell session with a file named `radio.c` on the SD

~~~sh
czgit init
czgit commit main /sd/radio.c first receiver
czgit branch rx main
# Edit /sd/radio.c before continuing
czgit commit rx /sd/radio.c add timeout
czgit diff main rx
czgit branch
czgit log
czgit show rx
czgit rm rx /sd/radio.c drop receiver
~~~

The direct commit form updates one path in the named branch. Each file
is limited to 256 KiB. Use the index below for multi-file commits.
Branch creation and removal from history leave working files untouched.
Use a branch name or unique lowercase ID prefix from any stored revision
for comparisons and branch creation. The dashboard queries the tips.
Log and comparison selection read consecutive 16-row windows by ID.
Parents, cursor positions and the pinned comparison ID span windows. A repository holds up to 64 branches (`CZGIT_BRANCHES`). Local v2/v3 IDs
and trees are specific to czgit; for a server they are converted (see Remotes). Unchanged
file contents are shared. Text diffs include one hunk per changed file,
with up to three lines of surrounding context. Binary changes show status only.

### Repositories

One SQLite file per repository, and no list of them besides the directory:

| | Database | Worktrees (`/wt` with czgitfs, else `/sd/wt`) |
|---|---|---|
| NAME | `/sd/git/NAME.db` | `NAME`, `NAME@TREE` |
| `local` (repo name `""`) | `/sd/czgit.db`, with czgitfs `/sd/czvfs.db` | any name that is not a repository |

`lib/czgit/repo.c` (`include/cz/czgit_repo.h`) is the only place that knows these paths. Every request carries the
repository in `czgit_request_t.repo`: `czgit_repo_of()` gives that of a path or worktree, `czgit_repo_pick()` that of a
working directory. The database stores full worktree names, so its file cannot be renamed. A name can be a repository
or a local worktree, not both.

`CZGIT_DESTROY` deletes a repository. Unless forced, it refuses staged, stashed or changed files, an unfinished merge or
rebase, and branches or tags with commits that no remote-tracking ref reaches. Then go the worktrees on the card,
the journals and, last, the database, so that a deletion cut short can be repeated. With czgitfs an open file or
directory of the repository stops it even when forced. A clone that fails deletes what it made.

### Remotes

| File | Contents |
|---|---|
| `lib/czgit/gitpack.c` | Git's pack, delta and tree formats. Portable, no database. |
| `lib/czgit/remote.c` | The database part: a job (`czgit_job_t`) runs in the czgit service as `CZGIT_REMOTE`. |
| `services/czgit/remote.c` | HTTPS, SSH, credentials and the commands `clone fetch pull push ls-remote auth config` (`czgit_net()`), in the caller's thread. No lock is held while it waits for the network. |

Fetching uses protocol version 2 (with `filter blob:limit` and `deepen` where the server offers them), pushing
version 0 with `report-status`. The pack is held in RAM (64 MiB at most) and its objects are checked by their
SHA-1 names. SHA-256 repositories and servers without version 2 are refused.

Tables, made on first use: `git_remotes`, `git_refs` (`origin/main`), `git_upstream`, `git_commits` (the original
commit object and its tree for each revision that a server knows), `git_trees`, `git_blobs` (Git name to content ID).

* **Fetch.** One transaction adds the commits, parents first. The ID of a revision starts with the 40 digits of its
  Git name, so prefixes agree with GitHub. Root commits and the edge of a shallow clone hang below the empty
  revision of `czgit init`; it is never sent, and a store that starts with files cannot have remotes. Of an octopus
  merge, two parents are kept locally. Times are UTC. git gc keeps what `git_refs` reaches.
* **Push.** A new commit starts from its parent's Git tree and changes only the paths that differ locally, so file
  modes, submodules and files that are not stored here survive. For a merge, such entries are merged three-way; when
  both sides changed one, the push stops. If the server refuses, the Git names of the new commits are forgotten.
  `--force` works like `--force-with-lease`.
* **Credentials.** `/sd/system/git-credentials` has the format of `git credential-store`, one line per origin
  (scheme, host and port). They are sent to that origin only, not after a redirect to another one, and are not
  settings because `cfg list` prints those. The author is in `git.name` and `git.email`.

* **SSH.** `git-upload-pack` or `git-receive-pack` runs as the command of a session (`cz_ssh_connect` with
  `split_stderr`, and `GIT_PROTOCOL=version=2` in the environment for fetching). One connection serves the whole
  exchange, so an answer ends at its flush packet instead of the end of an HTTP body. Only `/sd/system/ssh/id_ed25519`
  logs in. The fingerprint of github.com is in the source; other new hosts are asked about on a terminal and
  refused in the app. An https address of github.com without a token that is refused (401, 403, 404) is tried once
  more as `git@github.com:`; the stored address stays.

Tests: `git-remote`, `git-auth`, `git-repos` and `git-app` (`-k czgit`) run against `git http-backend` on the host, `git-ssh`
against its `sshd`, and all check the result with `git fsck --strict`. On the device, with GitHub: clone and pull
over HTTPS, and clone, push, pull and deleting a branch both over SSH with a deploy key and over HTTPS with a
fine-grained token (run 86 in docs/HW_BRINGUP.md). Not tested: transfers of several MB on the device, stopping one
halfway.

### Browsing on the device (0.15)

The dashboard shows branch names, stored subjects, timestamps and worktree
paths. Choose the branch where you want to work. Right or Enter opens the
selection. Left or Esc returns. A confirmation dialog has its own Yes/No
selection. Esc cancels it.

* **変更履歴** opens the graph across all branches at the selected tip.
  Open a commit for its message and actions. For longer messages, select
  全文 above the first action. The branch in the header stays the destination
  even when the cursor crosses lanes. Compare pins the selected revision.
  Choose the second point on the graph and check the displayed argument
  order. The diff can be reversed in place. Branch and tag use the selected
  revision directly. Replaying changes requires an attached worktree.
* **作業中の変更** shows paths in that worktree. 追加 stages the current
  file and 外す unstages it. A path with two different snapshots has a row
  for each. Review the staged diff before committing. Stash and reflog
  follow the file actions. An unfinished conflict or plan appears first.
* Shell-only operations such as bisect and history filtering stay outside
  the menus. Imported snapshots use the read-only message and checks views.

### Worktrees and checkout

Each worktree holds an independent copy under `/sd/wt/NAME`. The examples from here on use the local store; in
the repository NAME, a worktree called `agent` is `NAME@agent`. Use lowercase
ASCII letters, digits, underscores and hyphens (1 to 47 characters).
Choose an unattached branch on the dashboard and select チェックアウト.
Enter a new name to create a directory, or an existing worktree name to
switch it. The dashboard shows the path under the commit title. On an
attached branch, 作業フォルダを削除 removes a clean copy and retains its branch.

~~~sh
czgit worktree add stable main
czgit worktree add agent rx
czgit worktree list
cd /sd/wt/agent
# Edit radio.c here
czgit commit rx radio.c adjust timeout
czgit diff main rx
czgit branch test rx
czgit checkout test
cd /sd
czgit checkout rx agent
czgit worktree remove agent
~~~

`czgit checkout BRANCH [NAME]` defaults to the current worktree or
`work` outside one (NAME in the repository NAME). It accepts branch names only. To explore a revision,
create a branch from its ID first. A branch may occupy one worktree.
Shell paths are relative to the shell's current directory. GUI file
paths start at the selected branch's directory. The database stores
paths relative to that directory. Branches without a worktree use the
old SD root convention, excluding the reserved worktree area.

Checkout and removal refuse modified, missing or untracked files and
empty subdirectories. Stop writers before switching. Keep room for a
full copy and the SQLite journal. Verification supports up to 16 nested
directories, subject to VFS limits. The switch stages a new directory
and holds the old one until the database commits. A loss of power
between directory renames and the database commit can require manual
recovery. If `/sd/wt/.prev` or `/sd/wt/.next` remains, preserve both,
inspect their contents and compare with `czgit worktree list` before
restoring or moving them. Further switches stop while either exists.

### Reviewing and integrating changes

Run these commands inside an attached worktree. To follow this example,
start with stable and agent on the same revision, on main and rx respectively.
The GUI exposes index commands under 作業中の変更 for the selected worktree.
To merge, open the source commit in 変更履歴 and choose czgit merge.

~~~sh
cd /sd/wt/agent
# Edit two files
czgit status --short
czgit diff
czgit add radio.c radio.h
czgit ls-files
czgit diff --cached
czgit commit -m update radio interface
cd /sd/wt/stable
czgit diff main rx
czgit merge --ff-only rx
~~~

The first status column compares HEAD to the index. The second compares
the index to disk. A, M, D mean added, modified, deleted. ?? is untracked.
No output means no changes. Bare diff omits untracked files.
The index persists across reboots. Add captures exact file contents or
a tracked deletion. The shell accepts explicit file paths (511 bytes
total after expansion including separators), with no directory expansion,
patterns or ignore rules. Use the original FAT filename spelling.
Use `czgit restore --staged FILE` to unstage without changing disk.
Direct commit, removal and switching refuse a nonempty index.
Use `czgit switch BRANCH` to switch the current worktree. The explicit
`czgit merge --ff-only REF` requires a clean destination and a descendant.
The source worktree stays in place.

### Three-way merge

`czgit merge rx` integrates the committed tip of rx into the current branch.
Use a branch or a unique commit ID prefix. The GUI shows the destination
above the graph and the selected source ID below it. The command skips
ancestors, fast-forwards when possible and otherwise creates a two-parent
commit, even if the resulting tree matches the current tip. It walks both
parents to find the best common ancestor. Multiple best bases (criss-cross)
stop the operation. Revert and cherry-pick of a merge use its first parent.

The first two-parent commit upgrades a local v2 database to **v3** in the
same transaction. Back up before upgrading. Use czgit 0.8 or newer with v3.
Both parents participate in history, branch deletion checks, GC, fsck and
filter-repo. The read-only Git import format is unchanged.

Merge, revert, cherry-pick and stash apply/pop share the same rules.

* Start with an empty index. For stash, the saved index and the working
  copy are independently combined with the target commit. Local unstaged
  edits are applied to the resulting working file only.
* Identical edits are kept once. Separate line edits can be combined.
  Original bytes including CRLF and a missing final newline are retained.
  Automatic line merging requires UTF-8 without NUL, at most 16,384 lines
  per input, and at most 4,194,304 line pairs per comparison after trimming
  common prefixes and suffixes. The 256 KiB file limit still applies.
* Incompatible overlapping edits, different insertions at one point,
  delete/modify, different additions at one path and incompatible binary
  edits pause the operation. Failed pop keeps the stash. Keep other
  writers idle while applying the result.

### Manual conflict resolution (0.9)

On conflict, the app opens the first unresolved change. Reopen it under
作業中の変更 → czgit resolve in the affected worktree. Up/down scroll
the three versions. Right/Enter opens the choices. Left/Esc backs out
without discarding decisions. After the last choice, review the selected
lines and confirm 続行. ひとつ戻す reopens the last decision. 中止 discards
the draft. The worktree stays usable without conflict markers.

The same flow works from the shell inside the destination worktree.
Here a merge stopped at two separate conflicts.

~~~sh
czgit merge rx
czgit resolve
czgit resolve ours
czgit resolve theirs
czgit resolve undo
czgit resolve edit int retries = 5
czgit resolve --continue
~~~

* `ours` keeps the current side. `theirs` selects the incoming change,
  including the inverse for revert. For unstaged conflicts, ours is the
  file on disk and theirs is the proposed worktree result. The line
  number refers to the common base. The index and working file of a
  stash can require separate decisions.
* `edit TEXT` replaces a text conflict with one UTF-8 line (up to 511
  bytes, subject to shell or input widget limits). Its line ending comes
  from the base or the inserted text. Previews abbreviate each side at
  1000 bytes and abbreviate long summaries. Whole-file conflicts such as
  add/add, delete/modify and binary changes offer either side only.
  Untracked obstructions and unsafe local deletions still stop the
  operation. Move or save those files before retrying.
* Each choice is saved in the local SQLite DB. It includes any custom
  replacement text. A new operation can replace an unanswered prompt.
  Once a choice is saved, finish it or use `czgit resolve --abort` first.
  Keep czgit 0.9 or newer while decisions are pending. A forced history
  filter refuses to rewrite with saved decisions. Worktree removal and
  switching also require you to complete or abort saved choices first.
* Reopening replays the original inputs inside a savepoint. Only
  `--continue` publishes changes. A moved destination, changed stash
  identity or changed conflict invalidates stale decisions. Abort and
  restart in that case. Abort only removes the draft. It leaves files,
  commits and stashes alone. Applying a large series of choices may be
  slow because each step rechecks the merge.

### Rebase

Open the branch to rewrite, select the new base in 変更履歴, then choose
czgit rebase and confirm. In the shell run the command from the
branch's attached worktree. For example, replay the agent branch onto main.

~~~sh
cd /sd/wt/agent
czgit rebase main
~~~

Use a branch name or a unique stored commit prefix. Start with an empty
index and clean tracked files. Unrelated untracked files stay on disk.
The target's commit ID is fixed at the start. Only the current branch moves.
A descendant target fast-forwards. An ancestor target leaves history alone.
By default divergent histories replay local commits oldest first,
preserving messages and omitting empty results. The first parent
of the new chain is the selected base. The old tip enters the same GC grace
period as a force-deleted branch. The shell prints its short ID on success.
Use a separate branch at the old tip for longer retention.

On conflict the header identifies the original commit and its position in
the replay. **Ours** is the new base plus commits already replayed.
**Theirs** is the original commit being replayed. Use the manual resolution
screen above, including after reboot. A shell example for two conflicts is

~~~sh
czgit resolve
czgit resolve theirs
czgit resolve edit retry_count = 5
czgit rebase --continue
~~~

* Each decision advances to the next conflict. Use `czgit resolve undo`
  to step back. `czgit rebase --skip` or このコミットを除外 drops the
  **whole current commit**, including its non-conflicting changes.
  Review the result and continue. `czgit rebase --abort` cancels the draft.
  The shared resolve command also accepts --continue and --abort.
* The branch tip, working files and new commits remain unpublished until
  the replay succeeds. During a conflict, each preview recomputes the
  series inside a SQLite savepoint. Only the final file delta is published.
  This can take time on long histories. Keep other writers idle and allow
  room for the journal and replacement files. Keep version 0.11 or newer
  while a rebase is pending. Worktree switching/removal and forced history
  filtering are guarded even before the first decision.
* Plain rebase stops at a local merge or multiple best bases.
  Use --rebase-merges for a local merge. A merge already in shared history does not prevent replaying
  a linear series.

### Interactive rebase and --onto (0.11)

In the destination worktree of the branch you want to rewrite, use
`czgit rebase -i HEAD~4` to edit the most recent four commits. HEAD~N
follows first parents. Open a revision in 変更履歴.

* **czgit rebase -i** uses that revision as the upstream.
* **czgit rebase -i --onto** selects the new base first, then the upstream
  boundary. For `czgit rebase -i --onto main legacy` on rx, choose main
  and then legacy. Commits reachable from rx but outside legacy are
  replayed onto main. The legacy commit itself is excluded. The shell
  form without -i applies the same range immediately. Only the current
  worktree branch moves. An empty non-interactive range moves it directly
  to the new base. There is no optional branch argument.

The plan lists commits in execution order, oldest first initially. Up/down
select a row. Right/Enter opens its actions. 上へ and 下へ move that row
one place. A gold elbow connects a folded row to the preceding group.
The first retained row must be pick or reword. Each edit is saved to
the worktree's draft in the shared DB. Left/Esc leaves it open. Return
using **czgit rebase --edit-todo**. この順序で実行 runs the plan after
confirmation. 中止 discards it. The branch and working files are unchanged
until a successful run. Use the same app version until completion.

The CLI uses numbered rows instead of launching a text editor. Row
numbers start at one and reflect the current order after each move.

~~~sh
czgit rebase -i --onto main legacy
czgit rebase --edit-todo
czgit rebase --edit-todo move 3 2
czgit rebase --edit-todo squash 2
czgit rebase --edit-todo reword 1 Decode and validate LoRa packets
czgit rebase --continue
~~~

* `pick N` replays the original commit. `reword N MSG` replaces its
  message. `drop N` excludes it. Use pick to reset a row.
* `squash N` folds into the preceding retained group and appends the
  message after a blank line. `fixup N` folds the changes only. Reword
  the group leader to change the subject. The combined message must fit
  in 511 UTF-8 bytes. Shorten messages or use fixup if needed.
* Unchanged leading picks on the same base keep their original IDs.
  Folded patches are applied individually to a temporary tree and only
  the group result is committed. No intermediate commit is checked out.
* On conflict the plan is frozen. Resume via czgit resolve as above.
  The step number identifies the source row. Skip excludes that row,
  including its non-conflicting edits. Abort discards the plan and all
  decisions. Start a fresh plan to change the order after a conflict.
  Commit splitting, autosquash and exec are unsupported.

### Preserving merge history (0.12)

Select the new base in 変更履歴, choose **czgit rebase --rebase-merges**
and confirm. The shell also accepts a
separate boundary with --onto. Run one of these forms in the worktree
of the branch being moved.

~~~sh
czgit rebase --rebase-merges main
czgit rebase -r --onto main legacy
czgit rebase --rebase-merges=rebase-cousins main
~~~

The replay visits each revision reachable from HEAD but outside the
upstream history once, parents before children. The common fork point
maps to the destination. Older side branches keep their original fork
points by default (no-rebase-cousins). With rebase-cousins, external
parents of the selected commits map to the destination too. Other branch
tips and worktrees stay in place. The graph retains the original lanes
and messages. Empty ordinary patches fall through to their first parent.
A merge keeps both ordered parents even with an empty file delta, unless
both parents now identify the same revision.

Rebuilt merges run a fresh three-way merge. **Ours** is the rewritten
first parent and **theirs** the rewritten second parent. Review any
manual changes from old merges, which may need to be applied again.
Keep a backup branch before rewriting such history. Use czgit resolve
for conflicts and rebase --continue, --skip or --abort as above. Skipping
a merge follows its first parent. The upstream and destination are pinned
by ID across restarts. GC retains pending inputs and their ancestors.

Only two-parent local merges with a unique best common ancestor are
supported. Use -i -r to edit a merge graph. Keep 0.12
or newer installed until the operation finishes.

### Editing merge history (0.13)

Open the upstream in 変更履歴 and select
**czgit rebase -i --rebase-merges**. With **czgit rebase -i -r --onto**, select
the destination first, then the excluded upstream boundary. The shell
accepts -r and both cousin modes with -i.

The plan groups ordinary commits into runs between forks and merges.
A line joins rows in the same run, using the original lane color.
Row numbers follow the current execution order. In the shell, [3-5]
marks a run spanning rows 3 through 5. A merge such as **merge 2+5**
takes the resulting histories through rows 2 and 5, in that parent order.
An external parent is marked base (0 in the shell). It can retain its
original fork point under no-rebase-cousins.

Select an ordinary commit and use 上へ or 下へ within its run. Squash
or fixup joins the preceding retained group in that run. A gold elbow
marks the fold. A merge can be reworded or restored with pick. Its
position and parent links are fixed. Moving commits between runs and
editing Git label/reset/merge instructions directly are unsupported.

For the 0.13 demo, open main and choose up (gpio) as the upstream.
Move validate up one row, select squash, then この順序で実行. The
equivalent shell commands are

~~~sh
czgit rebase -i --rebase-merges up
czgit rebase --edit-todo move 5 4
czgit rebase --edit-todo squash 4
czgit rebase --continue
~~~

Reopen a saved draft with --edit-todo. During replay, resolve conflicts
as for --rebase-merges. Keep version 0.13 or newer until completion.

### Branches and history removal

In branch details, scroll below checkout to rename or delete. The shell
accepts `czgit branch -m OLD NEW` and `czgit branch -d NAME`. Renaming
keeps the worktree path and transfers staged changes. Safe deletion
requires the tip to be reachable from another branch. Shell-only
`czgit branch -D NAME` skips that check. Both reject the last branch,
an attached branch or pending staged changes. Deleting a name leaves
commits in the global log and they remain addressable by ID until
collected. Recover one with `czgit branch recovered ID` before pruning.

For **local v2/v3 databases only**, remove a path from every revision,
including commits with no remaining branch, and from every index.
Run the preview first. This shell operation implements the path exclusion
subset of git-filter-repo in czgit's own storage format.

~~~sh
czgit filter-repo --path accidental.txt --invert-paths --dry-run
czgit filter-repo --path accidental.txt --invert-paths --force
~~~

* Without `--force` the command only previews. Use one exact, case-sensitive
  repository-relative filename, or a prefix ending in a slash for a
  directory. No wildcards or automatic rename tracking. Repeat for other
  historical paths. Review shared content and keep worktree writers idle.
* The report counts matching tree entries, staged entries, commits whose
  IDs change, unique blobs removed and shared blobs retained. Revisions
  and descendants get new IDs in parent-first order. The graph, empty
  commits and branch bindings survive. Old IDs for affected commits stop
  resolving. Reopen any running viewer after a rewrite.
* One SQLite transaction updates history, clears affected tip reports,
  and removes unreferenced matching blobs with SQLite secure_delete enabled.
  Files on disk stay untouched and may now appear as untracked. Check
  status before adding files again. Commit messages, other paths containing
  the same bytes, exports, backups and external repositories are independent.
  This cannot guarantee physical erasure from flash. Rotate exposed secrets.
  Use the original Git repository to regenerate read-only v1 snapshots.

### Replaying a commit and saving work

On a local v2/v3 card, open an attached branch and choose 変更履歴.
Select one log entry, choose merge, revert or cherry-pick, check the destination
branch and confirm. Under 作業中の変更 the stash list previews up to five changed paths per
entry. Move up or down through the stack and open one for apply, pop or drop.

Run these examples from a bound worktree. Substitute your commit or branch.

~~~sh
czgit stash push -u -m radio
czgit stash list
czgit stash show 0
czgit cherry-pick rx
czgit revert HEAD
czgit stash pop 0
~~~

* Cherry-pick applies one commit's changes relative to its parent. Revert
  applies the inverse. Each records a new commit. Use HEAD, a branch or a
  unique commit ID prefix. Root commits and multi-commit ranges are unsupported.
* Bare `czgit stash` saves tracked edits and the index, then returns those
  paths to HEAD. Add `-u` to include untracked files. Stashes are shared
  across worktrees. The newest is 0. Use a number or `stash@{N}`.
  `apply` keeps the entry, `pop` removes it on success, and `drop` discards
  it immediately. Both restore the saved index by default. Use `show`
  for the full path list with index and worktree status columns.
* The app stages replacements in /sd/wt/.next and saves originals in .prev.
  A power cut can interrupt file publication. Preserve both directories
  and inspect them against the DB if recovery is requested.
* Active stashes protect saved blobs during GC. fsck checks stash links.
  Path filtering also removes matching saved paths and any resulting
  empty stashes. Do not downgrade with saved work, as older maintenance
  commands may remove the blobs.

### Local maintenance

Run these shell commands on a local v2/v3 card. There is no background GC.
The app holds the shared database lock for the duration of each command.

~~~sh
czgit count-objects
czgit fsck
czgit gc --dry-run
czgit gc
czgit gc --aggressive
~~~

* `count-objects` lists commits and distinct blobs, including pending and
  unreachable data. Sizes in bytes are SQLite page count times page size.
  Reusable space counts whole freelist pages. Used pages may contain slack.
* `fsck` checks SQLite integrity, branch tips, parent ordering and links,
  index, worktree bindings and stored blob SHA-256 values. It checks the
  format of commit IDs. The original commit hash inputs are not all
  recorded. It does not compare user files to commits or attempt repair.
* `gc --dry-run` estimates the number of revisions and blobs eligible for
  collection. Payload is the sum of removable blob lengths. Actual file
  shrinkage depends on indexes, page layout and existing free pages.
  Preview leaves the database unchanged, even with `--aggressive`.
* `gc` transactionally removes unreachable history after a 14-day grace
  period. All branch ancestors, protected tip ancestors and staged blobs
  survive. IDs remain stable even when a revision in the middle goes away.
  Reusable pages remain in the DB. Worktree files are never deleted.
* The clock starts when a branch is force-deleted. Older cards with
  unrecorded unreachable leaves start at the first non-preview GC. Check
  the device clock before running collection. A clock earlier than 2020
  suspends normal expiry. A jump forward may shorten the recovery period.
  Preview immediate deletion with `czgit gc --dry-run --prune=now`.
  **Adding `--prune=now` without dry-run bypasses the grace period.**
  Path removal by `filter-repo --force` remains immediate.
* `gc --aggressive` checks blob hashes and runs SQLite VACUUM after
  committing GC. It respects the same grace period by default. It rewrites
  the database, so use it sparingly on SD. Allow twice the current DB
  size plus 1 MiB free for the temporary file and journal. A failed VACUUM
  does not undo a committed GC. The command reports that case separately.
  The command is for storage reclamation, with no physical erasure guarantee.

### Local shell commands (0.14)

Use the shell in a checked-out worktree. File arguments below are relative
to its root, including from subdirectories. The new commands accept local
branches, lightweight tags, unique ID prefixes, HEAD, HEAD~N and HEAD@{N}.
The latter indexes the current branch's retained reflog. Tag names also
work with show, diff and the history pickers that use the shell resolver.
The 0.15 GUI exposes tag creation and reflog inspection.

~~~sh
czgit tag tested
czgit tag bench main
czgit tag
czgit describe --tags HEAD
czgit tag -d bench
czgit reflog
czgit reset --soft HEAD~1
czgit reset --mixed HEAD@{1}
czgit mv old.c src/new.c
czgit clean -n
~~~

* Reset defaults to mixed. Soft moves the branch and preserves the index
  snapshot. Mixed also clears staging. Both leave worktree bytes alone.
  **reset --hard REF discards tracked edits and staged additions.**
  A conflicting untracked file blocks the reset. Reflog records previous
  committed tips, including one transition per completed rebase. It cannot
  recover uncommitted edits. Pruning and filtering can invalidate old IDs.
  Use a tag for long-term retention. Keep 0.14 or newer for GC on cards
  with tags or an active bisect.
* mv moves one tracked file to an unused path and stages the contents on
  disk together with the source deletion. It can create parent folders.
* clean -n previews untracked files. Use -f to remove them, adding -d to
  descend into folders. Dot paths and staged paths are left alone. A
  .gitignore or nested .git blocks clean because ignore rules are unsupported.
  The normal 256 KiB file limit and rollback staging apply to removal.
* Tags are lightweight. describe uses the nearest tag on the first-parent
  chain. A branch wins a name collision. Use distinct names.

~~~sh
czgit grep -n timeout
czgit grep timeout tested
czgit blame src/radio.c
czgit blame tested src/radio.c
czgit range-diff v1..v2 v1..main
czgit bisect start main tested
czgit bisect good
czgit bisect bad
czgit bisect log
czgit bisect reset
~~~

* grep searches for a literal substring in tracked working files or a
  committed tree. It skips binary files. blame traces UTF-8 lines using
  first-parent edits at one path. It prints commit IDs and line numbers.
  No rename following. The merge engine's line and edit limits apply.
* range-diff pairs non-merge revisions by changed paths and before/after
  blob IDs, then by matching subject. The markers are = for equal, ! for
  changed, < for removed and > for added. It does not compute Git's
  similarity score or a nested patch.
* bisect start BAD GOOD requires a clean tree and a good first-parent
  ancestor. It **temporarily moves the current branch** to each test
  revision. Run your test there and mark the current revision good or bad.
  The interval survives reboot. Log displays the current bounds. Use
  bisect reset to return to the saved commit. Keep other writers idle.
  There is no automatic test runner, skip list or detached HEAD.

### Export to a PC

~~~sh
czgit archive -o /sd/source.tar tested
czgit bundle create /sd/main.bundle main
czgit bundle create /sd/all.bundle --all
~~~

Output must be a new file directly under /sd. Archive writes a ustar
snapshot of regular files. Bundle writes a full Git v3 SHA-256 bundle,
using stored DEFLATE blocks. A single revision exports as refs/heads/main.
--all exports local branch and tag tips with their reachable history.
Both parents of a merge are included. The exporter creates Git tree,
blob and commit IDs and uses a synthetic czgit identity, the stored
minute timestamp as UTC and regular file mode 100644. Original czgit
IDs, staging, stash and uncommitted files are not transferred.
Import into a matching object format on the PC, using the local path
where you copied the bundle.

~~~sh
git init --object-format=sha256 review
git -C review bundle verify /absolute/path/all.bundle
git -C review fetch /absolute/path/all.bundle 'refs/heads/*:refs/remotes/card/*' 'refs/tags/*:refs/tags/*'
git -C review fsck --strict
~~~

### Command coverage for 0.14

Measured by matching names against Git 2.56.1.windows.2. Run `git help`
for the common list (18/24) and `git help -a --no-external-commands --no-aliases`
for Main Porcelain (29/47) and all command sections before interfaces
(35/155). These are partial operations with independent storage, syntax,
output and exit behavior.

* Main Porcelain includes add, archive, bisect, branch, bundle, checkout,
  cherry-pick, clean, commit, describe, diff, gc, grep, init, log, merge,
  mv, range-diff, rebase, reset, restore, revert, rm, show, stash, status,
  switch, tag and worktree.
* Additional matches are blame, count-objects, fsck, help (usage only),
  ls-files (index paths) and reflog. Checks, resolve and filter-repo are
  excluded.
* Branch creation requires an explicit base. Log covers all stored revisions,
  show displays the message and rm records a deletion without unlinking.
  Remotes are Git servers over HTTPS only (see Remotes).
* Back up the DB and worktrees before upgrades. A local v2 DB acquires
  a staged table on first use by a writer. Older apps do not check it.
  Never downgrade with pending staged changes. After collection, revision IDs
  can have gaps. Use czgit 0.6 or newer for collected v2 databases and 0.8 or newer for v3.

### Imported Git snapshots

Version 1 snapshots remain read-only. Keep them on a separate image
from local history. Both formats use `/sd/czgit.db`, the local store, and init refuses
to overwrite it. Imported snapshots also support `czgit checks REF`.

From the workspace root on a PC with Git and Python, for example:

~~~sh
python3 tools/czgit.py . "$OUT/project.db" feat/zcode-markdown --limit 5
python3 tools/mkimage.py --emu --no-firmware --no-music -B "$OUT" -o "$OUT/project.img" --extra "$OUT/project.db=czgit.db"
~~~

Choose a fresh output filename. Select up to three local branches. The newest
8 commits across them are included by default. Set a positive `--limit` large
enough to include all selected tips. Exports over 16 commits use an edges
table and require czgit 0.5 or newer.
The exporter runs Git for each ordered pair and stores the resulting patches,
so size and export time grow quadratically. Times are UTC. Optional
`--reports FILE` takes a JSON object keyed by full commit ID, each with
`summary` and `checks` strings for dashboard status and captured output.
Re-export to refresh. Only committed text and supplied reports are displayed.
The graph shows edges between loaded rows. Complex merges can share lanes.

Use Up/Down to select or scroll, Right/Enter to open or reverse a diff,
Left/Esc to go back. Run `python3 tests/integration/czgit.py -B build/czgit`
for the disposable Git fixture, virtual SD and QEMU screenshots.
