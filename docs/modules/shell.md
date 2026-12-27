# shell — tty helpers, line editor, command shell, system/file commands

Commands combining terminal cancellation with other event sources can
register one IRQ-safe wake hook with `cz_shell_watch_input`, then use
`cz_shell_check_input` before blocking and after a wake. Registering NULL
detaches the hook. Detach before releasing the callback argument. The
serial console, on-screen terminal, SSH and USB serial tty signal input
and applicable close events.

Owner paths: `services/shell/**`, `include/cz/tty.h` (tty + shell sections), `include/cz/shell_keys.h`,
`tests/host/shell/**`.

## Files

| File | Content |
|---|---|
| `services/shell/sh_core.h` | portable core API (no kernel deps; also built by the host tests) |
| `services/shell/sh_ledit.c` | escape-sequence key decoder, history (50/tty), single-line editor with horizontal scrolling, kill/yank, tab completion (LCP, listing, escaping) |
| `services/shell/sh_parse.c` | tokenizer, path normalisation, date format/parse, "1.5" seconds parser |
| `services/shell/shell.c` | per-tty state, `cz_tty_*` helpers, readline glue, sessions, `cz_shell_exec/run`, redirection, builtins `help cd pwd history env export unset exit true false source sh stty` |
| `services/shell/sh_jobs.c`, `sh_state.h` | job control: `&`, Ctrl+Z, `jobs fg bg kill wait disown nohup`; the per-tty state |
| `services/shell/cmd_clip.c` | `clip`: the clipboard (`cz/clipboard.h`) |
| `services/shell/sh_serial.c` | `cz_serial_tty()` on the kernel console (`cz_console_read`, IRQ driven, no polling) + console shell thread started at `CZ_INIT_SERVICE` |
| `services/shell/cmd_fs.c` | `ls cat head tail hexdump cp mv rm mkdir rmdir touch df stat` (`cat`, `head`, `tail` read stdin without files) |
| `services/shell/cmd_text.c` | text filters `grep` (`-ivnclqFH`, `-e PAT` repeatable; `. [] * ^ $`), `wc` (`-lwc`), `sort` (`-nruf`, up to 8 MiB) |
| `services/shell/cmd_sys.c` | `echo clear free ps top uptime date dmesg sleep reboot poweroff set get uname version` |
| `services/shell/sh_edit.c` | `edit FILE` full-screen editor |
| `services/shell/sh_jobs.c` | background jobs: `cmd &`, `jobs kill wait logs`, the virtual tty |
| `services/shell/cmd_port.c` | `port`: list, call, send to and watch message ports; `port demo`, a service to try them with |

## APIs (include/cz/tty.h, additive)
* Output: `cz_tty_printf/puts/vprintf/write` — `\n` becomes `\r\n` on terminals (ONLCR); raw bytes when
  the command's output is redirected to a file. `tty->write` implementations receive bytes unmodified.
* Input: `cz_tty_getc(t, ms)` (byte), `cz_tty_getkey(t, ms)` (byte or `CZ_TTY_KEY_*` from
  `cz/shell_keys.h`: arrows, Home/End, PgUp/PgDn, Ins/Del, F1-F12, word moves, Esc). CR, LF, CR LF →
  `'\r'`; BS/DEL → 0x7f; NUL ignored; lone ESC after 100 ms. Errors `-CZ_ETIMEDOUT` / `-CZ_ECLOSED`.
* `cz_tty_readline(t, prompt, buf, len)` / `cz_tty_readline_ex(..., flags)` with `CZ_RL_NOECHO`,
  `CZ_RL_NOHISTORY`, `CZ_RL_NOCOMPLETE`; returns length, -1 (Ctrl+D on empty line / closed),
  `CZ_RL_INTERRUPTED` (Ctrl+C; plain readline returns 0). Keys: ←/→, Home/End, Ctrl+A/E/B/F,
  Ctrl/Alt+←/→, Alt+B/F, Backspace, Delete, Ctrl+D, Ctrl+K/U/W, Alt+Backspace, Ctrl+Y, Ctrl+L,
  ↑/↓ and Ctrl+P/N (history), Tab (commands in command position, VFS paths elsewhere).
* `cz_tty_size(t, &cols, &rows)` (fallback 80x24, `stty` override), `cz_tty_release(t)`.
* `cz_tty_set_onlcr(t, false)`: raw output on t (no CR insertion) and commands treat t like a file
  (no colours/columns, `top` batch, `edit` refuses); used by sshd for exec sessions without a pty.
* Shell: `cz_shell_run`, `cz_shell_exec`, `cz_shell_find`, `cz_shell_cwd`, plus
  `cz_shell_interrupted(t)` (Ctrl+C since the command started; polls input at most every 20 ms and
  yields), `cz_shell_sleep(t, ms)` (blocks on input, true if interrupted), `cz_shell_path`,
  `cz_shell_getvar/setvar`, `cz_shell_error`.
* Job control: `cz_shell_suspend(t)` (a full-screen command that got Ctrl+Z as a key),
  `cz_shell_background(t)`.
* Per-tty state (history, type-ahead, cwd, variables, `$?`) is keyed by the `cz_tty_t *`;
  `cz_shell_exec` on a tty without a session uses a temporary one.
* `cz_shell_interrupted(t)` is also true when the calling process was asked to stop
  (`cz_proc_stopping()`, include/cz/proc.h), so every command that checks it stops when its
  background job is killed.

## Shell language
`cmd; cmd && cmd || cmd`, `> file`, `>> file`, `NAME=value` (also before a command), `$NAME ${NAME}
$? $$ $0-$9`, `~`, `'single'`, `"double"` (with `$` expansion), `\` escapes, `$'ANSI-C \n \x3b'`,
`# comments`, history expansion `!! !N !-N !prefix` at the start of a line. Exit status 127 = not
found, 130 = interrupted, 2 = syntax error.

* **Pipes** `a | b | c` (up to 8 commands): every command but the last runs in its own thread (64 KiB
  stack) and they are connected by 4 KiB in-memory pipes (`sh_pipe_t`: a ring and a wait queue; a full
  pipe blocks the writer, an empty one the reader, nothing polls). A command's stdout is the pipe,
  `cz_tty_read`-style input comes from the previous one; when the reader ends, writes fail and the
  writer stops. The pipeline shares one interrupt flag, so Ctrl+C stops every stage. The status is the
  last command's.
* **Redirects** `> file`, `>> file`, `< file` (stdin from a file).
* **Globs**: unquoted `*`, `?` and `[abc]` / `[a-z]` / `[!x]` match names, in every path component
  (`/sd/my*/*.txt`); dot files only with a leading dot in the pattern; results sorted; a pattern that matches
  nothing stays as it is (as in sh); quoting or `\` makes them literal. Redirect targets are taken
  literally (not globbed).

* **Background** `list &`: like `;`, but everything since the previous `;` or `&` runs as a job. `&>` and `>&`
  are errors.

Not supported: command substitution, field splitting, control flow. Prompt `user@cardputer:/sd$ ` (green/blue; settings
`system.user`, `system.hostname`, `shell.color=0` disables colour). Default cwd/`$HOME` is `/sd` when
mounted, else `/`. `sh FILE`/`sh -c` run lines in the current session (an `exit` there only ends the
script); `source` is the same but `exit` ends the session.

## Job control
A command is a C function on a cooperative thread. What the shell does about it (`sh_jobs.c`):

* In an interactive session (console, Terminal app, SSH with a pty; each has its own jobs) every
  foreground pipeline and every `... &` is a job: a thread `sh:<command>` with a tty of its own. Commands
  never hold the session's tty, so a job can outlive it. At most 16 jobs per session, 64 KiB of stack each
  (plus one thread per further pipeline stage). `cd echo env exit export false history pwd true ...` run in
  the session's thread. A foreground job's `cd` and variables count for the session, a background job's do not.
* A `... &` job is also a process (`cz_proc_spawn`, priority LOW, [MULTITASKING.md](../MULTITASKING.md)): its number is a
  PID, `ps` / `ps -p` show it, and what it leaves open is closed when it ends. Foreground jobs are plain threads, numbered
  from 32768. A command registered with `CZ_SHELL_CMD_JOB` names a stack size and an entry point for that process:
  `node script.js &` runs directly on a 1 MiB stack.
* **`logs %n|PID`** prints the last 16 KiB a background job wrote, also of the last 8 that have ended.
* **Ctrl+Z / `kill -STOP %n`** set a request; a thread of the job sleeps at its next *stop point*: a read from
  the terminal, `cz_shell_interrupted()`, `cz_shell_sleep()`, or (foreground) output. `$?` is 148.
  `fg [%n]`, `bg [%n]`, `kill -CONT %n` go on. `%n %+ %- %%` and the number that `&` and `$!` give work.
* **`kill %n|NUMBER`** sets the flag Ctrl+C sets and ends the input: `Terminated`, 143. A background job
  gets the signal of its process too (`-INT`, `-TERM`, `-KILL`), and `kill PID` / `wait PID` also take processes that are not
  jobs. It is not a way to end any thread (ELF apps: `elf kill ID`).
* **What cannot be stopped:** a command that reaches none of these points (`ping` between its replies, a TLS
  handshake, a long computation) stops or ends at its next output, or runs to its end. A command that never yields
  still blocks the whole system.
* **Raw keys:** programs that read keys themselves (`python`, `ssh`, `recv`) get Ctrl+Z as a key. `edit` and
  `top` restore the screen and stop.
* **Input:** a background job that waits for a key without a timeout stops (`Stopped (tty input)`); polls
  with a timeout find nothing typed, so `ssh host cmd &` or `python file.py &` go on.
* **Output** of background jobs appears as whole lines above the line being edited; a partial line is held
  until its end or for the job's end. `Done`, `Exit n`, `Terminated`, `Stopped` come right away.
* `wait [%n|NUMBER]` (Ctrl+C leaves it), `jobs [-l] [-a]` (`-a`: of all sessions).
* **End of a session** (`exit`, connection lost, app closed): its jobs are killed, and the tty is released only
  when no thread is inside it. `exit` / Ctrl+D ask once when there are jobs. `disown [%n]` and `nohup CMD &`
  detach a job: it goes on, and `logs PID` still shows its output.
* Without a session (`ssh host 'a & b'`, `sh -c` from Python) `&` works too; the input is empty and the command
  line ends after its jobs.
* Two instances of a command run at the same time now. The shell's own commands keep no state in statics except
  `wakeups` (it prints the difference since the last call, whoever made it).

Nothing polls: the only periodic wakeups are a 20 ms look for Ctrl+C while a foreground job prints and 250 ms
in `wait`.

## Clipboard
`include/cz/clipboard.h` (implementation in `gui/term/clipboard.c`): one text for the whole system, UTF-8,
at most 64 KiB, in RAM only. `cmd | clip` and `clip < FILE` fill it, `clip` prints it (on a terminal control characters show
as `?`), `clip -c` empties it. `edit` cuts to it (Ctrl+K; several in a row collect) and pastes with Ctrl+V.

## Commands
help, echo [-n] [-e], clear, ls [-l] [-a] [-h], cd [dir|-], pwd, cat, head/tail [-n N], grep, wc, sort, hexdump [-s] [-n],
cp [-r], mv (copy+delete fallback across file systems), rm [-r] [-f], mkdir [-p], rmdir, touch, df, stat,
free, ps [-p], logs, port, top [-n frames] [-d secs] [-b] (q/Esc/Ctrl+C quit; CPU% from `cpu_us` deltas, idle from
`cz_idle_time_us`; batch mode when redirected), uptime, date [+%s] / date set "YYYY-MM-DD HH:MM:SS"
(also `cz_rtc_set`), dmesg [lines], sleep SECS, reboot, poweroff, history [-c] [N], set KEY VALUE /
get KEY [default] (settings store), uname [-a], version, env, export, unset, exit, true, false, source,
sh, stty [rows N] [cols N], edit FILE, clip [-c], jobs, fg, bg, kill, wait, disown, nohup.

`edit`: arrows, Home/End (Ctrl+A/E), PgUp/PgDn, typing, Tab, Enter, Backspace/Delete (join lines),
Ctrl+K cut line to the clipboard, Ctrl+V paste, Ctrl+S save, Ctrl+Q/Ctrl+C quit (twice if modified), Ctrl+Z stop
(job control), Ctrl+L redraw. Status line on the
last row; size from the tty; alt screen; only the cursor line is redrawn while typing (cheap on serial);
keeps CRLF files CRLF; adds a final newline.

## Tests
```
python3 tools/build.py -B build/shell -j4
tests/host/shell/run.sh            # host unit tests (ASan/UBSan) + all emulator scripts
tests/host/shell/run.sh host       # 203 checks: key decoder, editor, history, completion, tokenizer, lists and `&`, paths, dates
tests/host/shell/run.sh emu fs     # one script; VERBOSE=1 prints the serial log
```
Emulator scripts (`tests/host/shell/*.czs`, run with czrun, `{C-x}` = Ctrl byte via `czs.py prep`):
`basic` (syntax/vars/status/builtins), `lineedit` (cursor keys, Ctrl keys, history, completion,
Ctrl+C at prompt and during `sleep`, Ctrl+D), `sys`, `fs` (64 MiB MBR/FAT32 image built with mtools by
`czs.py sdimg` + /tmp ramfs; redirection, scripts, cross-fs mv, Ctrl+C on a 512 KiB hexdump),
`edit`, `pipes` (pipelines, stdin from `<`, the text filters, globs incl. no-match and quoting, exit
status of a failing stage), `power` (reboot + poweroff), `ssh` (`--net`: exec requests incl. byte-exact `cat` of binary files, an `ssh -tt` session via
sshd with a throwaway key in `/sd/system/ssh/authorized_keys`). All pass. The Terminal app was checked with screenshots (53x19 cells: ps/top/free fit,
editor and top restore the screen).

`tests/integration/test_jobs.py` (`run_all.py -k jobs`): job control on the console, `edit` / `top` stopped and
resumed, SSH sessions closed by `exit` and by a killed client with jobs running, the Terminal app closed with
jobs, copy and paste (docs/modules/term.md).

## Limitations / notes
* Commands from other modules must poll `cz_shell_interrupted()` themselves; there is no preemption.
* Commands reading input should use `cz_tty_getc/getkey` (not `tty->read`) so type-ahead is not lost.
* A resized terminal window: the line editor redraws at the next key (`sh_ledit_resize`; it assumes the terminal
  wrapped the old line again, as ours does), `edit` too; `top` at its next picture.
* Serial tty size is fixed at 80x24 (use `stty cols N rows M`); no ESC[6n size probing.
* Variables are per session, not exported to anything.
* czrun splits scripts on `;`; tests write `\x3b` (czrun decodes it in `serial`, the shell in `$'..'`).
* Not tested on hardware (real UART, LCD keyboard); hardware serial uses the same `cz_console_read` path.
