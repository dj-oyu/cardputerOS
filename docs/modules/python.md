# python — Python 3 (MicroPython port)

Owner paths: `lib/python/**`, `apps/python/**`, `third_party/micropython/**` (vendored, never edited),
`tools/micropython.py`, `tools/mpy_genhdr.py`, `tools/mpy_runtests.py`,
`tests/integration/test_python.py`.

CardputerOS runs Python with [MicroPython](https://micropython.org) (MIT), the Python 3
implementation for microcontrollers. It runs directly on the kernel, with no Linux and no libc
emulation. The language is Python 3.4+ with most later syntax (f-strings, `async`/`await`,
the walrus operator, …). See MicroPython's
[differences from CPython](https://docs.micropython.org/en/latest/genrst/index.html).

## Using it

The **Python** app in the launcher (`apps/python/python_app.c`, icon `>>>_`) opens the REPL on the
screen, in `/sd`. Ctrl+D or `exit()` returns to the launcher. HOME (Fn+Esc) also ends a running
program (KeyboardInterrupt, then the session ends and frees its heap). If the interpreter is busy
in another session, the message stays on screen until a key is pressed.

From any shell (the serial console, the Terminal app, SSH):

```
python                      interactive REPL (Ctrl+D or exit() leaves)
python FILE [ARGS...]       run a script, sys.argv = [FILE, ARGS...]
python -c CODE [ARGS...]    run CODE
python -m MODULE [ARGS...]  run a module as __main__ (searched in sys.path)
  -i        REPL after the script     -q  no banner
  --raw     start in the raw REPL     --heap SIZE  GC heap, e.g. 16M
```

The exit status is 0, the `sys.exit()` code, 1 for an uncaught exception and 130 after Ctrl+C.
`$?` holds it in the shell.

**REPL:** Tab completes names; Up/Down history; Ctrl+A/E/K/U/W line editing; auto-indent.
As on every MicroPython board, a block ends with an empty line. After auto-indent, press Enter
until the `...` line has no indent, then once more (or press Backspace first).
Ctrl+C interrupts a running program (loops, `time.sleep`, `input()`). Ctrl+E opens paste mode
(no auto-indent; Ctrl+D runs the block). `help()` and `help('modules')` work.

**Files:** the CardputerOS file system is mounted as `/`: `/sd` (the SD card) and `/tmp` (RAM).
`open()`, `os.listdir/stat/mkdir/remove/rename/chdir/getcwd/statvfs` and `with` all work.
Relative paths start from the shell's current directory.
MicroPython has no reference counting, so close files (or use `with`). Data written to an
unclosed file is not visible to others until the GC or the end of the session closes it. All
files are closed when `python` exits.
FAT refuses to open a file for writing while it is open for reading.

**Imports:** `sys.path` is `['', '.frozen', '/sd/lib']`. `''` is the script's directory (the
current directory for the REPL). Put your modules in `/sd/lib`. `.mpy` files
cannot be imported: MicroPython does not check bytecode, and a damaged or hostile file could
write anywhere in the kernel's memory.

**Trust:** Python runs inside the kernel, not at EL0 like ELF apps. It has no way to raw memory, but
it has the shell (`os.system`) and every file. Run only scripts you trust; ELF apps cannot put a
`.py` file outside their own folder.

**Modules:** builtins and `sys`, `os` (with `os.system(cmd)` running a CardputerOS shell command
and `os.getenv/putenv` on the shell variables), `time` (`time()`, `sleep*`, `ticks_*`,
`localtime()` with the time zone from Settings, `gmtime`, `mktime`), `math`, `cmath`, `random`,
`json`, `re`, `struct`, `binascii`, `hashlib` (sha256 only: sha1/md5 need an SSL backend),
`collections`, `heapq`, `io`,
`array`, `errno`, `select`, `asyncio`, `deflate`, `framebuf`, `gc`, `micropython`,
`platform`, `vfs`. `help('modules')` lists them.
Left out on purpose: `uctypes` (raw access to all memory) and `marshal` (it loads bytecode).
Not available yet: `machine`, `socket`/`ssl`, threads, and a module for the screen and keyboard.

**Memory:** each session gets its own GC heap (setting `python.heap_kb`, default 8192), at most
half of the largest free block. It also gets a 256 KiB C stack (`python.stack_kb`), which sets the
recursion depth (`RuntimeError: maximum recursion depth exceeded`, never a crash). Both are freed
when `python` ends. One `python` runs at a time; a second session gets "python: already running".

**Tools:** the raw REPL (Ctrl+A) implements the MicroPython board protocol. At an empty raw
prompt, Ctrl+D soft-resets the interpreter and prints `MPY: soft reboot`. `pyboard.py` and
`mpremote` (`connect` to the USB serial console, `tools/czterm.py`'s port) can use it to run code
and copy files. Start `python --raw` (or press Ctrl+A in the REPL) first.

## How the port is built

| File | Content |
|---|---|
| `third_party/micropython/` | Upstream release subset (py/, extmod/, shared/{readline,runtime,timeutils}, lib/{re1.5,uzlib,crypto-algorithms}, oofatfs headers), **unmodified**; pin in `CARDPUTER.json` (version, commit, archive sha256, tree hash) |
| `lib/python/module.json` | Upstream sources compiled besides `py/*` (`micropython.sources`), frozen Python (`micropython.frozen`: upstream asyncio + `lib/python/frozen/*.py`; that folder is optional, as git keeps no empty folders), `generate` hook |
| `lib/python/mpconfigport.h` | Feature set: `MICROPY_CONFIG_ROM_LEVEL_EVERYTHING` minus hardware/network modules; double floats, MPZ long ints, setjmp NLR, VM hook (Ctrl+C + cooperative yield every 5 ms) |
| `lib/python/mphal.c` | HAL: terminal I/O (`cz_tty_*`), input ring with Ctrl+C → KeyboardInterrupt, ticks/delays (wake on Ctrl+C), `time_ns`, random, `gc_collect`, `MICROPY_INTERNAL_WFE`. Waiting for input never polls (next paragraph) |
| `lib/python/vfs_cz.c` | `VfsCardputer`: MicroPython VFS on the CardputerOS VFS (`cz_open`…), `FileIO`/`TextIOWrapper`; registry of open handles closed at session end |
| `lib/python/sys_stdio.c` | `sys.stdin/stdout/stderr` (+ `.buffer`, `fileno()`, `flush()`, Ctrl+D = EOF) |
| `lib/python/inc/cz_modos.c`, `cz_modtime.c` | Port parts of `os` and `time` (`MICROPY_PY_*_INCLUDEFILE`) |
| `lib/python/cz_python.c` | `python`/`python3` shell commands, sessions (thread, heap, REPL/raw REPL, soft reset, `sys.atexit`) |
| `tools/mpy_genhdr.py` | Build-time generator (module.json `"generate"`). It writes `genhdr/mpversion.h`, `qstrdefs.generated.h`, `moduledefs.h`, `root_pointers.h` and `frozen_content.c`. It reads the core source list from `py/py.mk` and the static qstr tables from `py/makeqstrdata.py` with `ast`, but **executes nothing** from the vendored tree. Per-source scan cache in `build/<v>/gen/lib_python/scan/` |

**Waiting without polling.** Only terminal input wakes Python code that waits: Ctrl+C, and HOME
closing the tty. The port has no sockets, threads or IRQ callbacks that could schedule work. So:
* the REPL prompt, `input()`, `sys.stdin` and `select.poll`/`asyncio` with no timeout sleep in
  the tty's read until input arrives or the tty closes;
* `time.sleep` waits on the tty until its deadline.

On the device a 200 ms poll used to wake the Python thread 5-8 times a second while it waited
(HW_BRINGUP run 23). In a sleep, keys typed ahead are now read at once, so a Ctrl+C typed after
them still interrupts.

The generated files live in `build/<variant>/gen/lib_python/`. They are rewritten only when their
content changes, so a no-op build does not recompile the interpreter.

## Following MicroPython releases

`tools/micropython.py` pins, updates and verifies the vendored tree:

```
python3 tools/micropython.py status        # pinned version, tree pristine?
python3 tools/micropython.py check         # newer release upstream?
python3 tools/micropython.py update        # newest release (or --version vX.Y.Z, --dry-run)
python3 tools/build.py -B build/image --strict
python3 tools/micropython.py test -k build/image/kernel8.img     # upstream tests in QEMU
python3 tests/integration/run_all.py -B build/image -k python    # CardputerOS-side tests
```

`update` downloads the GitHub tag archive (cached in `tools/cache/micropython/`) and replaces
`third_party/micropython/` with the subset. It rewrites the pin and records the archive sha256
(`--sha256` checks a known one). `verify` detects local edits to the vendored tree. Fix problems in
`lib/python/` instead, because the next `update` overwrites the vendored tree.

When an update breaks the build, these are the places to adapt:
* a new core source in `py/py.mk` is picked up automatically;
* new or renamed `extmod`/`shared` files go in `micropython.sources` (module.json);
* a changed config option goes in `mpconfigport.h`;
* a changed generated-header format goes in the matching function in `tools/mpy_genhdr.py`,
  which follows `py/makeqstrdata.py`, `makemoduledefs.py` and `make_root_pointers.py`;
* a new upstream subdirectory the port needs goes in `SUBSET` in `tools/micropython.py`.

Rehearsed on 2026-12-19 in a copy of the tree. The pin was set to v1.28.0, then `check` reported
v1.29.0 and `update`, `verify`, the build, the upstream tests and `run_all.py -k python` all
passed, with no change to `lib/python` (80 files changed upstream; the new `py/nlrloong64.c` was
picked up from `py.mk`). The port also builds unchanged against v1.28.0.

### Upstream test suite

`tools/micropython.py test` extracts `tests/` of the pinned release into `build/mptest/<version>/`.
It writes the selected directories to an SD image (`/sd/t`) and runs each test as `python <test>.py`
from the shell of a QEMU guest, with `-j N` guests in parallel. It compares the output with the
upstream `.exp` file, applying upstream's regex rules for `tests_with_regex_output`. It skips what
upstream skips (native/viper emitters, a printed `SKIP`, `unittest`). Results go to
`build/mptest/<version>/results.json`, and failures go to `failed/<test>.{out,exp}`.

Most upstream tests have no `.exp`: upstream compares them with CPython. `--cpython` does the
same with the host `python3`, cached per test. That **executes the downloaded test files on the
build machine**, so it is opt-in. `lib/python/tests/expectations.txt` lists the tests that are
known to differ on CardputerOS (`skip`/`xfail` with the reason). The run fails only on new
failures, and it reports known failures that pass again.

Results for v1.29.0 (2026-12-19), on the default dirs (basics, float, micropython, misc, extmod,
unicode, import, io, stress):
* with `--cpython`: 897 pass, 2 fail, 158 skipped. One failure is `io/file_readline.py`, the FAT
  lock above, now listed as `xfail`. The other is `io/file_with.py`: the previous test left a file
  open, and files are now closed when `python` exits. After that fix `-d io,import` gave 45 pass
  and 1 known failure;
* `.exp` only (the default): 189 pass, the rest skipped (no `.exp`).

## Tests
* Hardware (Cardputer Zero, 2026-12-19, installed with `tools/czterm.py update`):
  * a script with argv runs and its `sys.exit(7)` gives `$?` = 7;
  * 1 MiB write to `/sd` takes 132 ms and reading it back 63 ms;
  * `asyncio.gather` works, `fib(24)` takes 183 ms, `sum(i*i for i in range(200000))` 172 ms;
  * Japanese text in `json` works; about 8 MB of GC heap is free.
* QEMU, the Terminal app: typing on the PV keyboard renders the REPL output on screen.
* `tests/integration/test_python.py` (`run_all.py -k python`) has these tests:
  * `python.command`: `-c`, exit status, tracebacks, `-h`;
  * `python.repl`: blocks, Ctrl+C in loops, `sleep` (also after keys typed ahead) and `input()`,
    recursion limit, Ctrl+D;
  * `python.files`: scripts with argv, imports beside the script, `-m`, `/sd` and `/tmp` I/O,
    `os.*`, `os.system`;
  * `python.stdlib`: json, re, hashlib, asyncio, …;
  * `python.rawrepl`: the board protocol and soft reboot;
  * `python.app`: the launcher app on screen, no timer wakeups of the Python thread while the
    REPL waits (`wakeups`), Ctrl+D, HOME during a loop and in `input()`, the interpreter
    released afterwards (`ui.apps` also opens it);
  * `python.music`: music keeps playing while a CPU-bound Python program runs (3.0 s of audio in
    3.0 s).
* `tools/micropython.py test`: the language and library, from upstream's own tests (above).

## Not done yet / ideas
* A `cardputer` module (screen through `framebuf`, keyboard events, battery, audio).
* `socket`/`ssl` on lwIP (the interfaces exist in `extmod/modsocket` / `modlwip`; needs a
  CardputerOS socket bridge), `_thread` (needs preemption or a GIL on cooperative threads).
* A process of its own at EL0, like ELF apps have (elf.md).
