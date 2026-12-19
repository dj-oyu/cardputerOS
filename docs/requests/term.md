# Requests from the term agent

## gui (gui/ui) — let terminal apps receive the Home key
`is_global_code()` in gui/ui/ui.c treats every `CZ_KEY_HOME` as the global HOME action.  On the
Cardputer Zero the Fn layer maps Fn+K to `KEY_HOME` (Linux "Home" = beginning of line), so in the
Terminal and SSH apps the Home key quits the app instead of reaching bash/vim/less.
Proposal (additive): an app flag `CZ_APP_F_RAW_KEYS` (or similar) for which only Fn+Esc and the
dedicated side button act as HOME, and `CZ_KEY_HOME` produced by the keyboard Fn layer is delivered
to the app.  If the side button also reports `CZ_KEY_HOME`, it could carry a distinguishing mod/flag
(e.g. a `CZ_MOD_BUTTON` bit) set by the input driver.  The terminal apps would then set the flag
(`apps/terminal`, `apps/sshclient`).  Until then Ctrl+A / Ctrl+E work in readline.

## apps (apps/settings) — optional "Terminal" section
Settings read by gui/term and the terminal apps (all integers):
`term.cursor_blink` (0/1, default 0), `term.bold` (double-strike bold, default 1),
`term.scrollback` (lines, default 1000, 0..10000), `term.fullscreen` (Terminal app hides the
status bar, default 0), `ssh.client.fullscreen` (SSH sessions full screen, default 1).
