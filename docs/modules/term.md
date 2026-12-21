# term — VT100/xterm terminal, Terminal app, SSH client app

Owner paths: `gui/term/**`, `apps/terminal/**`, `apps/sshclient/**`, `include/cz/term_vt.h`,
`tests/host/term/**`.

## What is built

| File | Content |
|---|---|
| `gui/term/vt.c` | Portable emulator core `cz_vt_*` (no kernel/gfx deps): UTF-8 decoder (invalid → U+FFFD, overlong/surrogates rejected), DEC-style parser (GROUND/ESC/CSI/OSC/DCS-ignore, C0 executed inside sequences, CAN/SUB abort, 8-bit C1 as decoded U+0080-9F), cell grid with row-pointer scrolling, scrollback ring, alt screen. |
| `gui/term/keys.c` | `cz_term_key_to_bytes[_ex]`: xterm key encoding. |
| `gui/term/term.c` | On-screen widget `cz_term_*` (tty.h + term_vt.h): diff renderer, render thread, tty adapter, scrollback view. |
| `gui/term/glyphs.c` | Procedural box drawing U+2500-257F (light/heavy/double), blocks U+2580-259F, braille, powerline E0B0-E0B3, DEC scan lines, diamond; ASCII fallbacks for glyphs the font lacks. |
| `gui/term/selftest.c` | `-D CZ_SELFTEST_TERM`: full-screen terminal + shell straight on the input HAL (no UI manager needed); F1/F2 draw colour/box demos. |
| `apps/terminal/terminal.c` | `CZ_APP(terminal, "Terminal")`: local shell (`cz_shell_run`) in its own thread on `cz_term_tty()`. |
| `apps/sshclient/sshclient.c` | `CZ_APP(ssh, "SSH")`: host list, connection form, host-key dialog, session terminal. |

### Emulation coverage
Cursor: CUU CUD CUF CUB CNL CPL CHA HPA HPR VPA VPR CUP HVP, CHT CBT, HT/HTS/TBC, BS/CR/LF/VT/FF,
IND NEL RI, DECSC/DECRC + CSI s/u (per-screen saved cursor incl. charsets/origin/pending wrap).
Editing: ED 0-3 (3 = clear scrollback), EL, ECH, ICH, DCH, IL, DL, SU, SD, REP, IRM, LNM, DECALN.
Scroll regions (DECSTBM) + origin mode (DECOM), autowrap with xterm pending-wrap semantics, wide
(East Asian / emoji) chars take 2 cells, combining marks are dropped.
SGR: 0-9, 21-29, 30-37/90-97, 40-47/100-107, 39/49, 38/48 `;5;n` `;2;r;g;b` and colon forms
(incl. colour-space id), 58 skipped; colours resolved to RGB565 (bold brightens 0-7). Italic/blink
stored, not drawn.
Modes: DECCKM 1, DECSCNM 5, DECOM 6, DECAWM 7, 12, DECTCEM 25, 47/1047/1048/1049, 2004, 2026
(render waits up to 200 ms for the end of a synchronized frame), DECKPAM/DECKPNM, DECSCUSR shapes.
Replies (via reply callback): DA1 `ESC[?62;22c`, DA2 `ESC[>1;10;0c`, DSR 5/6, DECXCPR, DECRQM
(ANSI and DEC), XTWINOPS 14/16/18, OSC 10/11 `?` colour queries. Charsets: G0-G3 ASCII/DEC
special graphics/UK, SO/SI. RIS, DECSTR. OSC 0/2 title stored; OSC 8/52/7, DCS, APC, PM ignored;
kitty keyboard queries (`CSI ? u`), modifyOtherKeys (`CSI > m`) ignored without side effects.

### Rendering
Font `cz_font_6x8`: 53x19 cells in the app area (320x158), 53x21 full screen; grid centred.
A shadow copy of the drawn cells (final colours + flags) is diffed every render, only changed cells
are drawn, then `cz_gfx_present()`. Rendering happens in a per-terminal `term-render` thread woken by
a semaphore (no periodic wakeups), rate-limited to ~33 fps; skipped while the display sleeps
(apps re-render on `CZ_UI_EV_REDRAW`). Cursor block/underline/bar; reverse, dim (50 % blend),
underline, strike, invisible; bold = bright colour + 1 px double strike (setting `term.bold`).
Palette tuned for the small LCD (VS Code-like, readable blue).

Wide characters (East Asian Wide/Fullwidth, two cells): `cz_font_6x8`'s fallback is
`cz_font_misaki8` (Misaki Gothic 8x8: kana, JIS level-1 and level-2 kanji, fullwidth forms, 6694
glyphs), and half-width katakana (U+FF61–FF9F) are in `cz_font_6x8` itself (Misaki's 4x8 glyphs).
A wide glyph fills both cells (12 px), drawn centred; reverse, underline, bold and a block cursor
span both cells. The right cell (`SH_WIDE_CONT`) is never drawn on its own: when only it changed, the
left cell is redrawn. A wide character the fonts lack is a 2-cell box. Checked on the device (run 38 in
docs/HW_BRINGUP.md): kana, kanji of both JIS levels, half-width katakana and fullwidth letters.

### Keys (`cz_term_key_to_bytes`)
Arrows `ESC[A` / application `ESCOA`, with modifiers `ESC[1;mA` (m = 1+shift+2·alt+4·ctrl; Fn/Sym
are layers, not modifiers). Home/End `ESC[H`/`ESC[F` (app: `ESCOH`/`ESCOF`), Ins/Del/PgUp/PgDn
`ESC[2~ 3~ 5~ 6~`, F1-F4 `ESCOP..S`, F5-F12 `ESC[15~..24~`. Ctrl+letter → 0x01-0x1a, Ctrl+@/Space/2
→ NUL, Ctrl+[ \ ] ^ _ (and 3-8, /, -, ?) → 0x1b-0x1f/0x7f, Alt → ESC prefix, Enter → CR,
Backspace → DEL (Ctrl: BS), Shift+Tab → `ESC[Z`, chars as UTF-8.
`cz_term_handle_key()` adds scrollback on the main screen: Shift+Up/Down (line), PgUp/PgDn
(page; Fn layer); while scrolled back plain Up/Down scroll, Esc/q return to live, any key that
produces input returns to live and is sent (bare modifier presses do not). A `[n/total]` marker
shows the position. On the alternate screen all keys (incl. PgUp/PgDn) go to the application.

### tty adapter (`cz_term_tty`)
write → emulator (+ONLCR `\n`→`\r\n`, `cz_term_set_onlcr`), render requested; read ← 2 KiB queue fed
by `cz_term_input()` (keys, paste, DA/CPR replies). `cz_term_tty_close()` makes reads return
`-CZ_ECLOSED`. get_size = cols/rows.

### Apps
* Terminal: HOME quits (tty closed → shell gets EOF; a busy command keeps the session alive in the
  background and frees it when it ends), `exit` quits (shell thread wakes the app via
  `cz_ui_request_redraw`).
* SSH: list = "+ New connection" + saved hosts (`ssh.client.N.host/port/user`, N < 16; passwords
  are never saved); a saved host offers Connect/Edit/Delete. Form: host (accepts `user@host:port`),
  port, user, password (masked; empty = key `/sd/system/ssh/id_ed25519`, then asked). Unknown host
  key → SHA256 fingerprint confirm dialog (known_hosts handled by net/ssh). Progress box while
  connecting, errors from `cz_ssh_last_error()`. Session: full screen 53x21 (`ssh.client.fullscreen`,
  default 1), pty resized to the terminal, DA/CPR replies go to the remote. Remote exit → toast
  (exit 0) or message with the status; connection loss → message with the error; back to the list.
* Settings: `term.cursor_blink` (0: steady cursor, saves wakeups; 1: 500 ms UI tick),
  `term.scrollback` (lines, default 1000, max 10000), `term.bold` (1), `term.fullscreen` (Terminal
  app, 0), `ssh.client.fullscreen` (1), `ssh.client.last_user`.

## Tests
* `tests/host/term/run.sh` — host cc + ASan/UBSan: 235 unit checks (wrap, cursor, regions, origin,
  erase/insert/delete, tabs, SGR incl. colon forms, alt screens, replies, save/restore, OSC/DCS,
  charsets, UTF-8 edge cases, wide chars, scrollback, REP, resize, key encoding) plus transcript
  replay: real output of vim (edit, wrap), vim scrolling (Ctrl-D/U/E/Y/F, :split, nowrap+zl), less
  (paging, search, quit), pico/nano, bash 3.2 (readline, long-line wrap, colours, `seq`, `ls -G`,
  `clear`) and a crafted htop frame (256/true colour meters, DEC line drawing, scroll region updates),
  compared at 30 checkpoints against tmux's screen (`capture.py` records them, needs tmux).
* `tests/host/term/render_host.c` + `png.py` — renders transcripts with the real 6x8 font on the
  host (mock gfx) to PNG for legibility review; also checks no out-of-bounds drawing.
* Emulator: `python3 tools/build.py -B build/term -D CZ_SELFTEST_TERM` then
  `python3 tools/emu/czrun.py -k build/term/kernel8.img --run 'wait term selftest: .* ready; type help\n; key PAGEUP+shift; shot a.png'`
  (shell output, scrollback, line editing, shell `top`, Ctrl+C, `stty` = 53x21 verified on screenshots).

## Limitations / TODO
* No mouse reporting, no left/right margins (DECSLRM), no double-width/height lines, no
  reflow on resize (scrollback is cleared when the width changes), no 132-column mode.
* Combining characters are dropped; wide glyphs missing from the fonts (Hangul, emoji) are drawn as a
  2-cell box. The Misaki glyphs are 8 px tall in a 6x8 grid: kanji are legible but dense.
* Application keypad mode is tracked but the Sym-layer keypad always sends plain digits.
* Bell is counted (`cz_vt_bell_count`) but not signalled (no visual/audio bell yet).
* No copy/paste UI yet (`cz_term_paste` exists, bracketed paste supported).
