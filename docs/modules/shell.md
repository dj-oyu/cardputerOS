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
| `services/shell/sh_serial.c` | `cz_serial_tty()` on the kernel console (`cz_console_read`, IRQ driven, no polling) + console shell thread started at `CZ_INIT_SERVICE` |
| `services/shell/cmd_fs.c` | `ls cat head tail hexdump cp mv rm mkdir rmdir touch df stat` |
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
* Per-tty state (history, type-ahead, cwd, variables, `$?`) is keyed by the `cz_tty_t *`;
  `cz_shell_exec` on a tty without a session uses a temporary one.
* `cz_shell_interrupted(t)` is also true when the calling process was asked to stop
  (`cz_proc_stopping()`, include/cz/proc.h), so every command that checks it stops when its
  background job is killed.

## Shell language
`cmd; cmd && cmd || cmd`, `> file`, `>> file`, `NAME=value` (also before a command), `$NAME ${NAME}
$? $$ $0-$9`, `~`, `'single'`, `"double"` (with `$` expansion), `\` escapes, `$'ANSI-C \n \x3b'`,
`# comments`, history expansion `!! !N !-N !prefix` at the start of a line, `cmd &` (background
job, see below). Exit status 127 = not found, 130 = interrupted, 2 = syntax error. Not supported:
pipes, `<`, globbing, command substitution, field splitting, control flow, `fg`/`bg`. Prompt `user@cardputer:/sd$ ` (green/blue; settings
`system.user`, `system.hostname`, `shell.color=0` disables colour). Default cwd/`$HOME` is `/sd` when
mounted, else `/`. `sh FILE`/`sh -c` run lines in the current session (an `exit` there only ends the
script); `source` is the same but `exit` ends the session.

## Commands
help, echo [-n] [-e], clear, ls [-l] [-a] [-h], cd [dir|-], pwd, cat, head/tail [-n N], hexdump [-s] [-n],
cp [-r], mv (copy+delete fallback across file systems), rm [-r] [-f], mkdir [-p], rmdir, touch, df, stat,
free, ps [-p], jobs, kill, wait, logs, port, top [-n frames] [-d secs] [-b] (q/Esc/Ctrl+C quit; CPU% from `cpu_us` deltas, idle from
`cz_idle_time_us`; batch mode when redirected), uptime, date [+%s] / date set "YYYY-MM-DD HH:MM:SS"
(also `cz_rtc_set`), dmesg [lines], sleep SECS, reboot, poweroff, history [-c] [N], set KEY VALUE /
get KEY [default] (settings store), uname [-a], version, env, export, unset, exit, true, false, source,
sh, stty [rows N] [cols N], edit FILE.

## Background jobs
`cmd args &` runs one command (the one right before `&`; `a && b &` runs `a` in the foreground and
backgrounds `b`) in a new process (`cz_proc_spawn`, priority LOW, default 64 KiB stack) and prints
`[N] PID`. `$?` is 0 once it has started (127 if the command does not exist). The job runs on a
virtual tty. Commands registered with `CZ_SHELL_CMD_JOB` request a minimum
stack and an entry point for that process. For example, `node script.js &`
runs directly on a 1 MiB process stack. The foreground path retains the
normal entry point even when invoked from a nested shell.

The virtual tty has these properties:
* stdin is at end of file: a blocking read returns `-CZ_ECLOSED`; a timed read (the shell's input
  polling, `cz_shell_sleep`) waits on `cz_proc_sleep_ms` and returns early on a kill;
* output goes to a 16 KiB ring buffer (oldest bytes dropped) without LF -> CR LF or colours;
  `logs` prints it;
* 80x24; cwd, variables and `$?` are copied from the session that started it.

The job is independent of that session: it keeps running when an SSH session closes. The table
keeps 16 jobs, shared by every session; a finished job stays listed (and its log readable) until
its slot is needed. Commands:
* `jobs`: `[N] PID state seconds command`; state `running`, `stopping` (a signal was sent),
  `unresponsive` (KILL ignored for 5 s), `done(rc)` or `killed(rc)`.
* `kill [-INT|-TERM|-KILL|-2|-15|-9] PID|%N...` (default TERM; works for any PID).
* `wait [PID|%N...]`: waits for the jobs (all running ones without arguments) and returns the
  last status; Ctrl+C stops waiting (130). While it waits it checks for Ctrl+C every 100 ms.
* `logs PID|%N`: the job's output.
* `ps` has a `PID` column (0 = kernel threads); `ps -p` lists processes: PID, PPID, state, threads,
  CPU, timer wakeups/s over its life, tracked memory, name.

`edit`: arrows, Home/End (Ctrl+A/E), PgUp/PgDn, typing, Tab, Enter, Backspace/Delete (join lines),
Ctrl+K cut line, Ctrl+S save, Ctrl+Q/Ctrl+C quit (twice if modified), Ctrl+L redraw. Status line on the
last row; size from the tty; alt screen; only the cursor line is redrawn while typing (cheap on serial);
keeps CRLF files CRLF; adds a final newline.

## Tests
```
python3 tools/build.py -B build/shell -j4
tests/host/shell/run.sh            # host unit tests (ASan/UBSan) + all emulator scripts
tests/host/shell/run.sh host       # 145 checks: key decoder, editor, history, completion, tokenizer, paths, dates
tests/host/shell/run.sh emu fs     # one script; VERBOSE=1 prints the serial log
```
Emulator scripts (`tests/host/shell/*.czs`, run with czrun, `{C-x}` = Ctrl byte via `czs.py prep`):
`basic` (syntax/vars/status/builtins), `lineedit` (cursor keys, Ctrl keys, history, completion,
Ctrl+C at prompt and during `sleep`, Ctrl+D), `sys`, `fs` (64 MiB MBR/FAT32 image built with mtools by
`czs.py sdimg` + /tmp ramfs; redirection, scripts, cross-fs mv, Ctrl+C on a 512 KiB hexdump),
`edit`, `power` (reboot + poweroff), `ssh` (`--net`: exec requests incl. byte-exact `cat` of binary files, an `ssh -tt` session via
sshd with a throwaway key in `/sd/system/ssh/authorized_keys`). All pass. The Terminal app was checked with screenshots (53x19 cells: ps/top/free fit,
editor and top restore the screen).

## Limitations / notes
* Commands from other modules must poll `cz_shell_interrupted()` themselves; there is no preemption.
* Commands reading input should use `cz_tty_getc/getkey` (not `tty->read`) so type-ahead is not lost.
* Serial tty size is fixed at 80x24 (use `stty cols N rows M`); no ESC[6n size probing.
* Variables are per session, not exported to anything; no job control.
* czrun splits scripts on `;`; tests write `\x3b` (czrun decodes it in `serial`, the shell in `$'..'`).
* Not tested on hardware (real UART, LCD keyboard); hardware serial uses the same `cz_console_read` path.
