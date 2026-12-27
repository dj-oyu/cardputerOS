# term — VT100/xterm terminal, Terminal app, SSH client app

Owner paths: `gui/term/**`, `apps/terminal/**`, `apps/sshclient/**`, `include/cz/term_vt.h`,
`tests/host/term/**`.

## What is built

| File | Content |
|---|---|
| `gui/term/vt.c` | Portable emulator core `cz_vt_*` (no kernel/gfx deps): UTF-8 decoder (invalid → U+FFFD, overlong/surrogates rejected), DEC-style parser (GROUND/ESC/CSI/OSC/DCS-ignore, C0 executed inside sequences, CAN/SUB abort, 8-bit C1 as decoded U+0080-9F), cell grid with row-pointer scrolling, scrollback ring, alt screen. |
| `gui/term/keys.c` | `cz_term_key_to_bytes[_ex]`: xterm key encoding. |
| `gui/term/term.c` | On-screen widget `cz_term_*` (tty.h + term_vt.h): diff renderer, render thread, tty adapter, scrollback view. |
| `gui/term/select.c` | Portable: words, lines and text of a selection (`cz_vt_sel_range`, `cz_vt_copy_text`), paste encoding. |
| `gui/term/copy.c` | Copy mode, paste, mouse selection, OSC 52 policy. |
| `gui/term/clipboard.c` | The system clipboard (`cz/clipboard.h`). |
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
special graphics/UK, SO/SI. RIS, DECSTR. OSC 0/2 title stored; OSC 52: see "Copy and paste"; OSC 8/7, DCS, APC, PM ignored;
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

### Size changes (`cz_term_resize`)
Terminal and SSH call `cz_ui_set_reflow` (`term.reflow`, default 1; docs/modules/gui.md, "Larger screens") and fit the
grid to the screen at every REDRAW: 160x61 in a maximised window at 1080p. `cz_vt_resize` joins the rows
autowrap continued (`CZ_VT_A_WRAP`), in the scrollback too, and breaks them at the new width; the cursor
stays on its character. The alternate screen is cut or padded, as its program repaints it. A full screen keeps
its last line at the bottom, so more rows bring lines back from the scrollback; a cleared one stays cleared. Copy
mode and a selection end. SSH sends the new size to the host. The LCD shows the 53 columns around the cursor
(`lcd_follow`): from column 0 while the cursor is within them. Rendering a large grid yields every 4 ms.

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

### Copy and paste (`copy.c`, part of `cz_term_handle_key`: Terminal, SSH and Python)
| Key | Does |
|---|---|
| Ctrl+Shift+C or Fn+Y | copy mode; with a selection: copies it |
| Ctrl+Shift+V or Fn+V | paste |
| Shift + ←/→/Home/End (Ctrl: by words) | copy mode with a selection from the cursor |

In copy mode nothing reaches the program, and its output does not move the text on the screen:

| Key | Does |
|---|---|
| arrows (built-in keyboard also F Z X C, `input.nav_keys`), PgUp/PgDn, Home/End | move, also into the scrollback |
| Ctrl + ←/→, Ctrl + ↑/↓, Ctrl + Home/End | by words, by 5 lines, to the start / end of everything |
| Space or V · W · L · A | select by characters · words · lines · everything |
| Enter, Y or Ctrl+C | copy and leave |
| Esc, Q | drop the selection, then leave · leave |

* A selection begun with Shift lies between two places between characters (`sel_caret`), so that Shift+← takes the character
  before the cursor and → gives it back; the other keys of the copy mode turn it into a range of characters. Shift+↑/↓ scroll
  until something is selected. On the alternate screen the program gets all of them.
* Positions are line numbers since the terminal was created (`cz_vt_line`), so a selection stays on its text while
  output scrolls. A row that autowrap continued has `CZ_VT_A_WRAP` in its last cell: such rows are joined
  without a line end. Blanks at line ends are dropped; both halves of a wide character belong together. A
  word is a run of letters, digits and `-_./~:@%+=?&#,` (paths, URLs).
* **Paste** (`cz_term_paste_encode`): line ends become CR; other control characters except Tab are dropped, C1 too,
  with and without bracketed paste (an ESC could end the brackets). Several lines for a program without
  bracketed paste (such as our shell) ask first (`term.paste_confirm`, default 1): each line end acts as Enter. A paste
  waits outside the 2 KiB key queue until it is read, so none is lost; Ctrl+C drops the rest. The SSH app sends it to the
  host in 1 KiB pieces.
* **Mouse** (`cz_term_pointer`; LCD cursor and HDMI desktop; Terminal and SSH apps): drag selects and copies when the button goes
  up, double click a word, triple click a line, middle button pastes, right button clears, wheel scrolls
  (arrow keys on the alternate screen).
* **OSC 52**: a program, also on a remote host, could plant text for the next paste, so writes are ignored unless
  `term.osc52=1` (read when the terminal opens; at most 64 KiB, with a message on the screen). Reads never get an answer.

### tty adapter (`cz_term_tty`)
write → emulator (+ONLCR `\n`→`\r\n`, `cz_term_set_onlcr`), render requested; read ← 2 KiB queue fed
by `cz_term_input()` (keys, paste, DA/CPR replies). `cz_term_tty_close()` makes reads return
`-CZ_ECLOSED`, and writes too. get_size = cols/rows.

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
  app, 0), `term.reflow` (1), `term.osc52` (0), `term.paste_confirm` (1), `ssh.client.fullscreen` (1), `ssh.client.last_user`.

## Tests
* `tests/host/term/run.sh` — host cc + ASan/UBSan: 1473 unit checks (wrap, cursor, regions, origin,
  erase/insert/delete, tabs, SGR incl. colon forms, alt screens, replies, save/restore, OSC/DCS,
  charsets, UTF-8 edge cases, wide chars, scrollback, REP, resize, key encoding) plus transcript
  replay: real output of vim (edit, wrap), vim scrolling (Ctrl-D/U/E/Y/F, :split, nowrap+zl), less
  (paging, search, quit), pico/nano, bash 3.2 (readline, long-line wrap, colours, `seq`, `ls -G`,
  `clear`) and a crafted htop frame (256/true colour meters, DEC line drawing, scroll region updates),
  compared at 30 checkpoints against tmux's screen (`capture.py` records them, needs tmux).
* `tests/host/term/render_host.c` + `png.py` — renders transcripts with the real 6x8 font on the
  host (mock gfx) to PNG for legibility review; also checks no out-of-bounds drawing.
* The same script: 61 checks of selections, OSC 52, paste and clipboard (`test_select.c`) and 37 of copy mode, mouse, resize and
  paste with key and pointer events (`render_host --copy`). In QEMU: `run_all.py -k jobs` (`copy-keys`, `copy-ssh`, `copy-mouse`).
* Emulator: `python3 tools/build.py -B build/term -D CZ_SELFTEST_TERM` then
  `python3 tools/emu/czrun.py -k build/term/kernel8.img --run 'wait term selftest: .* ready; type help\n; key PAGEUP+shift; shot a.png'`
  (shell output, scrollback, line editing, shell `top`, Ctrl+C, `stty` = 53x21 verified on screenshots).

## Limitations / TODO
* No mouse reporting, no left/right margins (DECSLRM), no double-width/height lines, no 132-column mode.
* The Python app keeps 53 columns (its window enlarges the text). Resizing has run in QEMU only.
* Combining characters are dropped; wide glyphs missing from the fonts (Hangul, emoji) are drawn as a
  2-cell box. The Misaki glyphs are 8 px tall in a 6x8 grid: kanji are legible but dense.
* Application keypad mode is tracked but the Sym-layer keypad always sends plain digits.
* Bell is counted (`cz_vt_bell_count`) but not signalled (no visual/audio bell yet).
* The Python app has the copy keys but no mouse selection. No rectangular selection and no search in copy mode.
* Copy and paste and job control have run in QEMU only, not on the device.
