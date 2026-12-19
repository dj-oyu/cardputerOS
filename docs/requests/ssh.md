# Requests from the ssh agent (net/ssh)

## shell (services/shell): raw output switch per tty
`cz_tty_write/printf/puts` turn "\n" into "\r\n" on every tty that is not a
redirect.  For `ssh cardputer <command>` (exec channel, no pty) the client
expects raw bytes, e.g. `ssh cardputer cat /sd/file.bin > file.bin`.  Today
net/ssh undoes the conversion ("\r\n" -> "\n") on such channels, which is
lossy for data that really contains "\r\n".

Please add (tty.h, additive):

    /* Output post-processing for t: on = LF -> CR LF (default), off = raw. */
    int cz_tty_set_onlcr(cz_tty_t *t, bool on);

net/ssh already calls it through a weak reference (net/ssh/sshd.c, `sh_exec`)
right before `cz_shell_exec()` and stops stripping CRs once it exists.

## shell: "end of input" vs "hang-up"
`poll_input()` treats any negative tty read as a closed tty and interrupts the
running command.  SSH has a separate end-of-input (client stdin closed, e.g.
`ssh cardputer cat f < /dev/null`), so server channels now report only the
final CLOSE / connection loss as a negative read and never signal EOF.  If the
shell ever wants stdin EOF (e.g. `cat` without arguments), a distinct return
code such as `-CZ_EAGAIN`/`0 + flag` would be needed; nothing to do right now.
