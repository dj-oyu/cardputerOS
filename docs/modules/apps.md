# apps: Launcher, Settings, Files, System (apps/launcher, settings, files, about)

Owner: apps agent. Paths: `apps/launcher/**`, `apps/settings/**`, `apps/files/**`, `apps/about/**`,
`tests/host/apps/**`.

| App id | Title | What it does |
|---|---|---|
| `launcher` | Home | Hidden app, started by the UI manager. Big clock (with *Show seconds* the seconds are small, right of the minutes on the baseline; in 12-hour mode AM/PM sits above them), weekday and date, network line (WiFi bars + SSID + IP; *Wired LAN* + IP with a network icon while the default route is wired, `ak_net_wired`; when the line is too long the label is shortened — the SSID with "..", *Wired LAN* to *Wired* — never the address), battery line, and a carousel of every non-hidden app. The clock is redrawn on the wall-clock minute, or just the seconds on every wall-clock second (`ak_ms_to_next`). |
| `settings` | Settings | Display, WiFi, Bluetooth, Sound, Keyboard, Terminal, SSH server, Power & battery, Date & time, Storage, About. |
| `files` | Files | `/sd` browser: text and hex viewer, play audio, copy, cut, paste, rename, delete, new folder, info. |
| `about` | System | Live monitor: CPU load (idle-time delta), clock and temperature, memory, battery, uptime, threads (CPU %, stack). |

## JavaScript on SD

Use the pinned `q.crate`, `memchr.crate` and `zlib.tar.gz` described below. Put the contents of `lib/node/sd`
in `/sd/tools/node/`. The QEMU test creates a disposable card for this.

For byte conversion diagnostics, copy `tests/integration/node_text_bench.mjs`
to the emulated SD card and run `node /sd/node_text_bench.mjs`. It checks
the results against the previous JS loops, then measures five conversions
of the same unaligned 32,769-byte window per encoding. The values are
median guest microseconds. Use them only for comparisons in the same VM.
The native paths borrow the input view and write directly into QuickJS
string storage. UTF-16LE uses narrow storage when all high bytes are zero.
The decoder and validators yield between 32 KiB blocks.
Install the Rust `aarch64-unknown-none` target for the allocation-free
WebSocket frame functions. The upgrade handshake uses the bundled SHA-1
code only for the RFC 6455 challenge. It leaves TLS policy unchanged.

```sh
rustup target add aarch64-unknown-none
python3 tools/build.py -B build/node -j3 --strict -D CZ_NODE -D CZ_NODE_TRACE
python3 tests/integration/node.py -B build/node --trace
python3 tests/integration/node_net.py -B build/node --trace
python3 tests/integration/node_base64.py -B build/node
```

To test package resolution with an unpacked copy of `ms@2.1.3`, append
`--ms /path/to/ms` to the node.py command. The test checks the hashes of
package.json and index.js and runs the package only on the QEMU guest.

For a combined build add `-D CZ_NODE` to the TypeScript build, pass
`--node` to `lib/typescript/pack.py` for basic runtime declarations, and run
`python3 tests/integration/node.py -B build/ts --typescript`. Both hosts link
one engine. Each invocation owns its JS globals, module cache, heap budget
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
Timer handles live in a binary heap ordered by monotonic deadline and
insertion order. The dispatcher reads the first deadline and referenced
handle count without scanning the heap. Numeric cancellation IDs are
indexed only after conversion. Socket progress refreshes the existing
unreferenced handle in place. Readiness checks that transfer no bytes
do not extend it. HTTP detaches each exchange's timeout listeners on release.
The VM counts open and unreferenced endpoints separately. Idle HTTP
clients use the same unref operation as other sockets and regain a
reference on checkout. VM teardown closes every endpoint regardless
of its reference state.
UDP binds share the TCP and DNS handle table. The lwIP receive callback
queues a pbuf and signals the VM semaphore. The VM reads one datagram per
turn into an allocation sized to the packet and transfers it to QuickJS.
The native queue drops arrivals beyond 32 pending datagrams per socket.
An empty datagram produces a zero-length Buffer. An empty queue lets the
VM sleep until the next notification.
Run `python3 tests/integration/node_net.py -B build/node --trace` to test
multicast delivery, group cleanup and shared binds on loopback. Add
`--pv` to exercise the default IPv4 route and local delivery on the
emulated Ethernet interface with the network helper installed. This test
uses a static guest address and a guest-local UDP responder on 127.0.0.1:53
to check concurrent DNS completion, caching and negative answers.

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
The TLS integration test also exercises fetch, interrupted response bodies,
file replacement on RAM and FAT, and typed HTTPS transfers with `--typescript`.
For streaming request bodies, HTTP frames each view as a chunk of up to
16 KiB. Fetch waits for drain or a queued socket callback before asking
for another view. EOF writes the final chunk. A failed source tears down
the request without an end marker. The upload test checks all bytes of a
3 MiB SD file in the loopback server under a 2 MiB VM limit.
Fetch pauses socket reads at 32 KiB or 64 queued chunks, allowing the current
socket read to finish. Draining the queue resumes reads. A streaming write
coalesces bytes into 16 KiB blocks with one outstanding write per download.
Each VM has eight writer slots, eight file reader slots and eight directory
slots. The worker packs directory entries as type bytes and NUL-terminated
names. The VM creates Dirent objects without per-entry stat requests.
Directory reads and close operations are serialized per handle, and the
worker closes abandoned cursors on shutdown. A file reader
requests one chunk at a time. The worker transfers the native allocation to
QuickJS and trims short reads before handing over ownership. Close requests
share the worker FIFO so they cannot overtake a pending read. Shutdown
closes remaining readers and discards unpublished files. The node.py suite
copies a 3 MiB file plus a short tail under a 2 MiB VM limit and checks the
digest, byte ranges, UTF-8 splits, early close and rollback on failure. The
loopback test downloads 3 MiB under a 2 MiB VM limit and verifies the result
in a fresh VM. It also expands a gzip fixture to 3 MiB through a manual
pipeline, automatic Fetch decoding and a Web DecompressionStream.
All use the same pull transforms. HTTP framing and checksum validation must both finish
before a streaming file is published. The limit excludes OS network buffers
and filesystem caches.
The JS write queue signals backpressure at 16 KiB and retains partial
writes until send space returns. Module loading is synchronous. Network
stack buffers live outside VM accounting. Run
`python3 tests/integration/node_net.py -B build/ts --typescript`
to compile and run the DNS and TCP sample on a disposable card.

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

Run `python3 tests/integration/node_io_bench.py -B build/node --low-memory`
with tracing enabled to compare JSON reads in fresh VMs. Each run measures
the median of five reads after warmup on a 256 KiB quoted ASCII string,
excluding Response construction. The byte path allocates one trailing zero
when joining chunks for JS_ParseJSON. This private byte is never returned
to readers. Invalid UTF-8 takes the replacement-decoding path.
The same benchmark measures JSON.stringify on ASCII, mixed UTF-16 text
and 256 short records. Each mode uses a separate VM and checks its output.
Compare the same mode across builds. Times are guest microseconds and
peak allocations include the test data.

The allocation-free WebSocket header writer, masking loop and NEON JSON
scanner are shared with the Linux build. Their canonical files are
`crates/cz-net/src/ws_wire.rs` and `crates/cz-json/src/json_neon.rs`.
Run `python3 tools/sync_node_core.py /path/to/cardputer-zero-llrt` to check
the local snapshot, or add `--update` to refresh it. Builds work offline
from the snapshot. Check both targets after changes. Keep I/O, allocation,
VM ownership and wakeups in the respective hosts.

When CZ_NODE is enabled, the shared QuickJS engine uses an ARMv8 NEON
scanner for unescaped runs. UTF-8 input stops at the first high byte for
the engine's Unicode decoder. Narrow JS strings already contain Latin-1
code units, so those bytes can be copied directly during serialization.
Quoted keys and values go into the final StringBuffer. QuickJS retains
its own escape handling, surrogate logic, traversal, reviver and replacer.
Parsing still materializes the result eagerly.

TCP, HTTP and file streams use the same StringDecoder. It borrows each
input view during write and copies only unfinished groups into four bytes
of scratch space. Buffer, TextDecoder and text file reads use the engine's
existing UTF-8 scan. For malformed input, core::str::Utf8Chunks supplies
the replacement boundaries and writes directly into a wide QuickJS string.
This path reserves at most one UTF-16 unit per input byte. The ordinary
JS_NewStringLen entry point retains its internal surrogate behavior.

The Base64 test uses a fresh traced VM per path and a 64 KiB compact ASCII
input. It reports the median of five batches of eight decodes, in guest
microseconds per decode. Compare paths within one run. The peak includes
the VM and benchmark input. QEMU timings do not predict hardware throughput.
QuickJS encodes directly into a JS string. For compact inputs of at most
64 KiB, Buffer decodes with setFromBase64 into its own destination. Longer
inputs and permissive Node syntax use the native decoder in lib/node/bytes.c.
The latter yields every 64 KiB and also implements Base64 byteLength without
allocating the result. The strict system Base64 codec is unchanged.

The filesystem and DNS modules import `callbacks.js` directly to avoid
loading the inspection and formatting code. `node:util/types` checks
QuickJS class IDs from the pinned engine's generated enum. Both the
standalone and combined builds use the same enum. The synchronous loader
resolves the comparison module once per VM for `util.isDeepStrictEqual`
and `assert`.

The first numeric Buffer method lookup loads `buffer-numbers.js` from
the SD tool directory synchronously. The VM caches the methods and their
conversion arrays. Keep the file alongside `bytes.js` when updating the SD.

Buffer search uses the no_std memchr crate (Unlicense option). The VM
borrows both byte views during each native call. String needles are encoded
once. Each window covers 64 KiB of candidate starts or the needle length,
whichever is larger. Windows overlap by one less than the needle length
to retain matches across boundaries. The kernel gets a yield between
windows. A synchronous search still occupies the calling JS thread.

The provisional launch budget splits free main heap equally between the new
VM and other workloads. An explicit smaller limit can be set per run.
QuickJS checks its allocation counter. The backing allocator also checks
requests against the same budget, counting arena blocks and TLSF headers.
Rounding, temporary reallocations, the 1 MiB worker stack, file buffers
and other tasks are outside the guarantee of either check. This snapshot
does not reserve RAM or isolate programs. `CZ_NODE_TRACE` reports the VM
counter before teardown, backing peak and remaining bytes after teardown.

### Preparing TLS files

Public roots are optional SD data. Download a dated bundle from
[curl CA Extract](https://curl.se/docs/caextract.html) and verify its digest.
The helper pins the example below, filters unsupported signature hashes and
stages the result outside the source tree. For a newer release supply its
published hash with `--sha256`. The bundle uses MPL 2.0 and does not include
all browser trust constraints. Keep the bundle and private keys out of Git.
Python `cryptography` is needed on the build host for preparation and tests.

```sh
curl -fL https://curl.se/ca/cacert-2026-12-03.pem -o build/node/cacert-2026-12-03.pem
python3 lib/node/ca.py build/node/cacert-2026-12-03.pem build/node/tools/node/ca.pem
python3 tests/integration/node_tls.py -B build/node --public-bundle build/node/tools/node/ca.pem
python3 tests/integration/node_tls.py -B build/ts --typescript
```

Copy the resulting `ca.pem` next to the SD scripts. The test generates
disposable credentials on a separate virtual card. It checks TLS failures,
CA and CRL changes, server renewal and simultaneous HTTP and HTTPS I/O.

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

The optional `CZ_TYPESCRIPT` build links the QuickJS-NG execution core and
a worker that loads trusted tools from `/sd/tools/typescript/` on request.
The compiler, declaration library, `ui.d.ts`, `service.js` and `driver.js` live entirely on
the card. Replace them together and restart zcode to update the tool without
relinking the OS. Scripts use a JS context with no native module loader,
file APIs or network bindings. Use trusted card images.

Prepare the build inputs on the host. The scripts verify pinned SHA-256
digests. `CZ_TS_DEPS` can point at another directory containing `q.crate`
and, for `CZ_NODE`, `zlib.tar.gz` and `memchr.crate`. Only the streaming core of zlib is built.
The allocator charges workspaces to the owning VM. Each native step borrows
at most 16 KiB of input and 16 KiB of output and releases both pointers
before returning. Pipeline consumers control when the codec resumes.
The editor also needs the Rust dependencies described below.

```sh
mkdir -p build/ts
curl -fL https://static.crates.io/crates/rquickjs-sys/rquickjs-sys-0.14.0.crate -o build/ts/q.crate
# Required only for CZ_NODE
curl -fL https://zlib.net/zlib-1.4.tar.gz -o build/ts/zlib.tar.gz
curl -fL https://static.crates.io/crates/memchr/memchr-2.8.3.crate -o build/ts/memchr.crate
python3 tools/build.py -B build/ts -j3 --strict -D CZ_ZCODE -D CZ_IME_SKK -D CZ_TYPESCRIPT
curl -fL https://registry.npmjs.org/typescript/-/typescript-5.9.3.tgz -o build/ts/ts.tgz
python3 lib/typescript/pack.py build/ts/ts.tgz build/ts/tools/typescript
python3 tools/mkimage.py --emu --no-music --no-firmware -B build/ts \
    --extra build/ts/tools/typescript=tools/typescript -o build/ts/dev.img
python3 tests/integration/typescript.py -B build/ts --editor
python3 tests/integration/typescript_sd.py -B build/ts
node tests/host/zcode/service.cjs build/ts/tools/typescript
python3 tests/integration/zcode_service.py -B build/ts
python3 tests/integration/zcode_service_stale.py -B build/ts
python3 tests/integration/zcode_workspace.py -B build/ts
python3 tests/integration/zcode_tsx.py -B build/ts
```

The driver checks one UTF-8 source file up to 1 MiB with strict type checking,
ES2022 output, ES modules and `lib.es5.d.ts` declarations. The CLI creates a
fresh context. The editor calls the TypeScript Language Service directly,
without an LSP transport or Node runtime. It retains a worker and snapshots
through successive queries, releasing them on exit or after 60 s of inactivity.
After a cold load, completion reuses the current directory snapshot. Other
queries refresh it. The scan examines at most 512 entries and loads up to
32 neighboring `.ts`, `.tsx` or `.jsx` files totaling 2 MiB, with a 1 MiB per-file limit.
Nested projects, npm packages and tsconfig are outside this scope. The UI
limits each result list to 64 items. Completion sorting uses a code-unit
comparator on engines without Intl.Collator. Each worker gets
a 2 MiB stack, a 128 MiB JS allocation limit and a 90 s cooperative deadline.
SD reads yield every 32 KiB. TypeScript and Node workers yield at VM
checkpoints when a higher-priority thread becomes runnable or their
time slice expires. A background `tsc` checks for stop requests during
loading, at those checkpoints and before creating the output file.
The editor sends a shared Rope snapshot and takes the result on redraw only
if the version still matches. The SD service returns each diagnostic's
UTF-16 start and length. Ropey maps both boundaries to UTF-8 byte positions
before the renderer marks the selected diagnostic across wrapped rows.
The tab, status and diagnostic bars and cursor-adjacent popups share the
ShapoGFX screen context with the text renderer. The editor keeps its glyph
metrics and Japanese font fallback. Only the foreground editor presents.
See [controls](../USAGE.md#typescript).

### Native JSX applications

The SD compiler and editor share the `UI.createElement` and `UI.Fragment`
factories and component signatures from `ui.d.ts`. JSX emits without a React
dependency. Run the emitted ES module with `jsapp /sd/App.js` in a CZ_NODE build.
Install the complete node SD directory, including ui.js. A separate OS
process owns the VM and its callbacks. The default export renders a bounded
tree (96 widgets, depth 16, 127 UTF-8 bytes per label). A frame swap publishes
native data to the foreground thread. Keys wake the same semaphore as sockets.
Only the foreground app draws, using an RGB565 target shared by the glyph
renderer and a temporary ShapoGFX wrap. Release the wrap before freeing its
pixels. The five second cooperative JS deadline resets after event waits.
Run `python3 tests/integration/node_ui.py -B build/ts` with CZ_NODE and
CZ_TYPESCRIPT to check TSX emission, focus, activation and teardown.

With CZ_ZCODE, Run / Preview lends a snapshot of the active Rope to a
modal session. A 2 MiB process stack hosts the single-file TypeScript
compiler when needed. The checker and preview serialize access to one
compiler VM and reset QuickJS's stack top on each change of caller. The
existing checker worker releases the VM after 60 seconds idle or on exit.
The preview reuses parsed declarations and the last successful output for
the same input text and language. Only generated JS enters the fresh Node
VM. Close zcode before replacing tools on SD. CLI invocations remain cold.

With CZ_NODE, optionally use `python3 lib/typescript/pack.py build/ts/ts.tgz
build/ts/compact --node --gzip` and deploy the contents of that fresh
directory to `/sd/tools/typescript`. Plain `typescript.js` takes priority
over `typescript.js.gz`. The compressed source uses the runtime's zlib
and is checked before evaluation. Build with `-D CZ_TS_TRACE` for phase
times in microseconds. Run `python3 tests/integration/zcode_preview.py
-B build/ts --gzip` to exercise compressed loading and warm edits.

The entry module uses the in-memory source and the document's real path for
relative imports. No temporary JavaScript file is written. The editor owns
the overlay and joins the process on Esc or HOME before resuming edits or
retaining the draft. This keeps each frame tied to exactly one revision.
Run `python3 tests/integration/zcode_preview.py -B build/ts` for unsaved
TSX, JS output, HOME during compilation, reopening and dismissal.

## Shared SKK input (optional, QEMU)

Install the Rust `aarch64-unknown-none` target. The standalone build uses
`rustc` directly and requires no editor dependencies. To try it with a
local EUC-JP dictionary, place the packed file at `/sd/zcode.skk` on the
virtual card. The integration test creates its own card and can also run
without `--dictionary` using a small fixture.

```sh
python3 tools/build.py -B build/skk -j2 --strict -D CZ_IME_SKK
python3 apps/zcode/skk_pack.py /path/to/SKK-JISYO.L build/skk/zcode.skk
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
packer sorts literal okuri-nasi readings into 4 KiB pages. Dictionary expressions
are skipped. Conversion reads selected pages by binary search on Space.

```sh
python3 apps/zcode/skk_pack.py /path/to/SKK-JISYO.L build/zcode/zcode.skk
python3 tests/integration/zcode_ime.py -B build/zcode --dictionary build/zcode/zcode.skk
python3 tools/mkimage.py --emu --no-firmware --no-music -B build/zcode \
    --extra build/zcode/zcode.skk=zcode.skk -o build/zcode/zcode-jp.img
```

This milestone uses a bounded UTF-8 buffer with snapshot history and a line-based
Markdown subset. It redraws on events and blocks on the UI queue while idle.
Layout yields during long scans. Saving still runs synchronously in the app thread.
It checks for external changes before saving. New files use exclusive creation.
Updates sync a temporary file and move the previous file aside before installing
the new one. This is not power-loss atomic.
See [controls and limits](../USAGE.md#zcode-optional-emulator-build).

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
  The page ticks for live values.
* `ak_job_run()` runs blocking calls (connect, scan, pair) in a worker thread. A progress box
  is shown meanwhile, and its message buffer is re-read every 80 ms, so it can be updated live.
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
  then `cz_ui_statusbar_draw()` so the change shows at once.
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
  pair, connect, use as audio output (A2DP), disconnect and forget. While Settings is pairing,
  the passkey or comparison code appears in the progress box (pairing handler). Device icons
  come from the class of device, or from the LE appearance.
* Sound: `audio.volume`, plus `cz_audio_set_volume`. `audio.keyclick` (see requests). The output
  row reads headphones, speaker or Bluetooth. The test chime is synthesised (48 kHz).
* Keyboard: `input.repeat_delay_ms` (0 = off) and `input.repeat_rate_ms`. The keyboard driver
  reads them within 2 s. "Arrows without Fn" is `input.nav_keys` (default 1, see
  `cz_ui_set_text_input` in docs/modules/gui.md), read by the UI at every key press.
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
  status bar.
  "Sync now" calls `cz_sntp_sync`. Manual set calls `cz_wallclock_set` and `cz_rtc_set`.
* Storage: `cz_statfs("/sd")`. Shows a no-card state, and offers "Browse files", which launches
  `files`.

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
  switches to 8x16; H switches to hex; ≤512 KB). Audio files play with `cz_player_play_file`.
* Tab opens the action menu. "Play folder" uses `cz_player_play_dir(dir, recursive, start)`.
* Shortcuts: Ctrl+C/X/V copy, cut and paste (into the same folder makes "name copy.ext").
  Ctrl+R renames and Ctrl+N makes a new folder. Ctrl+D or Delete deletes (with a confirm).
  Ctrl+I shows info.
* Copy and delete work on whole trees (`fops.c`). They report progress, Esc cancels, and a
  failed copy cleans up after itself. Copying a folder into itself is refused, and so is
  deleting `/` or `/sd`.

## Tests
* `sh tests/host/apps/run.sh`: host cc with ASan/UBSan. `test_appkit` passes 110 checks and
  `test_fops` passes 27 (POSIX shim).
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
* Key click is stored (`audio.keyclick`), but nothing plays it yet (see `docs/requests/apps.md`).
* Pairing auto-accepts numeric comparison, because the remote IO capability is not exposed. The
  code is shown so the user can compare it on the other device.
* The Files viewer loads at most 512 KB. Copy has no overwrite prompt: pasting onto an
  existing name gives it a unique name.
