# ssh: SSH-2 server (sshd) with SFTP and scp, client, `ssh` / `sshd` / `ssh-keygen` commands

Owner paths: `net/ssh/**`, `include/cz/ssh.h` (additive), `tests/host/ssh/**`.

## Files
| File | What |
|---|---|
| `net/ssh/ssh_os.h` | Platform layer: `ssh_io_t` (read/write/close), wait queues, threads, clock, log, files. Host build: `-DCZ_SSH_HOST` |
| `net/ssh/ssh_int.h` | Internal types: buffers, keys, `ssh_conn_t`, `ssh_chan_t`, `ssh_server_cfg_t`, limits |
| `net/ssh/buf.c` | Wire encoding (string, mpint, name-list), errors, `cz_ssh_last_error` |
| `net/ssh/key.c` | Ed25519 keys, openssh-key-v1 read/write, fingerprints, authorized_keys, known_hosts, `cz_ssh_keygen/pubkey` |
| `net/ssh/transport.c` | Version exchange, packets, ciphers/MACs, KEX + rekey, strict KEX, ext-info, tx lock |
| `net/ssh/chan.c` | Channels: windows, data, EOF/close, requests; a channel is a `cz_tty_t` |
| `net/ssh/server.c` | Portable server: auth (password, publickey), session channels, idle timeout, rate limiting |
| `net/ssh/sftp.c` | File transfer (portable): an SFTP v3 server (the `sftp` subsystem; OpenSSH's `sftp` and its `scp` since 9.0) and the classic scp protocol (`scp -t` / `scp -f`, what `scp -O` runs) |
| `net/ssh/client.c` | Portable client (`cz_ssh_connect` ...) |
| `net/ssh/os_cz.c` | Target platform layer (cz_sock, cz_waitq, threads, VFS, `/sd/system/ssh`) |
| `net/ssh/sshd.c` | Target sshd: settings, host key, listener thread, `cz_sshd_*`, `CZ_INIT_SERVICE` |
| `net/ssh/cmds.c` | Shell commands `ssh`, `sshd`, `ssh-keygen` |
| `tests/host/ssh/` | macOS build (`build.sh`), unit tests, `host_sshd`, `host_ssh`, interop suite `run.sh` |

## Protocol
* KEX `curve25519-sha256`, `curve25519-sha256@libssh.org`; host key `ssh-ed25519`.
* Ciphers: `chacha20-poly1305@openssh.com` (preferred), `aes128-ctr`, `aes256-ctr` with `hmac-sha2-256` or
  `hmac-sha2-256-etm@openssh.com`. No compression.
* `kex-strict-c/s-v00@openssh.com` (Terrapin fix), `ext-info-c/s` (server sends `server-sig-algs`).
* Rekey from either side: after 512 MB per direction, when the peer asks, or `ssh_tp_rekey()`. The host key
  must not change during a rekey.
* IGNORE / DEBUG / UNIMPLEMENTED are handled; unknown messages get UNIMPLEMENTED; global requests get
  REQUEST_FAILURE.
* Crypto comes from `lib/crypto` (crypto agent). Nothing is copied.

## Threads and memory (footprint)
* Server: one listener thread (blocks in `cz_sock_accept`). Per connection: one thread (32 KB stack) that reads
  packets and runs KEX. Per shell or exec channel: one session thread (64 KB stack, like the serial shell).
  At most 4 connections and 4 channels per connection.
* Client: one reader thread (24 KB) per connection. The `ssh` command adds an input thread (8 KB).
* Buffers: one 32 KB receive ring per channel (= SSH window), packet buffers sized on demand (max 64 KB).
  About 50 KB plus stacks per idle connection. Code: 44 KB text, 0.7 KB bss.
* A channel is freed by `ssh_chan_reap()`, which any thread of the connection may call after a send that blocked.
  It leaves a channel alone while a session thread uses it (`busy`) or one of its messages is being handled (`pins`).
* No polling. Everything blocks on a socket or wait queue. Idle loops wake every 15 s (server) and 1 s (the
  `ssh` command's output loop). TCP keepalive is 300 s.

## Server (sshd)
* Starts at `CZ_INIT_SERVICE` when `ssh.enabled` (default 1), waits for an IP (`cz_net_wait_ip`), then listens
  on `ssh.port` (default 22) on all addresses, so it keeps working when the IP changes.
* Host key: `/sd/system/ssh/ssh_host_ed25519_key` (+ `.pub`) in openssh-key-v1 format, created on first
  start. Without a writable SD card it is kept in RAM only (warning in the log). The log shows the SHA256
  fingerprint, as does `sshd status`.
* Auth: password = setting `ssh.password` (default `cardputer`, empty = password login off); user name =
  `ssh.user` (empty = any name). Publickey ed25519 from `/sd/system/ssh/authorized_keys` (OpenSSH format,
  options before the key are allowed and ignored). Max 6 tries, 60 s to log in, 0.5 s x failures delay,
  plus a global 3 s delay when there are more than 10 failures per minute.
* Sessions: `pty-req` (size, TERM), `shell` -> `cz_shell_run`, `exec` -> `cz_shell_exec`, `window-change`
  -> tty size, `env` ignored, `exit-status`, EOF, close. With a pty "\n" -> "\r\n" (onlcr). Without a pty
  the shell's "\r\n" is turned back into "\n", so `ssh dev cat f > f` gives the same bytes (see requests).
* `ssh.idle_timeout` (seconds, default 1800, 0 = off) counts traffic in both directions.
* **File transfer** (`ssh.sftp`, default 1): the `subsystem sftp` request starts `ssh_sftp_serve` on the
  channel; `exec` of `scp -t PATH` / `scp -f PATH` (also `-r`, `-p`, `-d`) runs the classic protocol (the shell
  command `scp`, which does nothing useful outside a channel). Both work on the channel's raw byte stream.
  * SFTP version 3 as OpenSSH speaks it: open/read/write/close, stat/lstat/fstat, setstat (size, times),
    opendir/readdir, remove, mkdir/rmdir, realpath, rename, and the `posix-rename`, `statvfs` and `fsync`
    `@openssh.com` extensions. No symlinks (FAT). Packets up to 256 KiB (OpenSSH's limit), reads up to 64 KiB,
    16 open handles.
  * Paths: the client sees the device's absolute paths and starts in `/sd` (`sftp` shows "Remote working
    directory: /sd"). Permissions are fixed (`0755` folders, `0644` files: FAT has none); uid/gid 0.
  * mDNS (net/core) announces `_sftp-ssh._tcp` next to `_ssh._tcp` while this is on.
* API: `cz_sshd_start(port)`, `cz_sshd_stop()` (also ends sessions), `cz_sshd_running()`,
  `cz_sshd_sessions()`, `cz_sshd_fingerprint()`, `cz_sshd_port()` (0 = not listening).

## Client
* `cz_ssh_connect(opts, &c)` connects, checks the host key, logs in, and opens pty+shell (or exec when
  `opts->command`). Then `cz_ssh_client_tty(c)` is a `cz_tty_t`: `read` returns remote output (stdout and
  stderr) and `-CZ_ECLOSED` at the end, `write` sends keys. Also `cz_ssh_client_resize`, `_send_eof`,
  `_closed`, `_wait(c, ms)` (exit status), `_exit_status`, `_close` (do not use the tty after it).
  On failure `cz_ssh_last_error()` gives the reason.
* For programs that speak a protocol over `opts->command` (czgit): `split_stderr` keeps stderr out of the tty
  (`cz_ssh_client_stderr()` has its first 400 bytes), `env` sends one `NAME=VALUE`, and
  `cz_ssh_client_write_some()` waits for window space with a timeout, so that a transfer can be stopped.
* Host keys: `/sd/system/ssh/known_hosts` (OpenSSH format, `[host]:port` for ports other than 22). Unknown
  host: `confirm_hostkey(ctx, "SHA256:...")`, or accept and save when the callback is NULL (TOFU).
  Changed key: refused with "HOST KEY CHANGED".
* Login order: publickey (`opts->key_path` or `/sd/system/ssh/id_ed25519`), then password
  (`opts->password`, then `ask_password` up to 3 times), then keyboard-interactive.
* `cz_ssh_keygen(path, overwrite, pub, len)` and `cz_ssh_pubkey(path, pub, len)` (OpenSSH key files).

## Shell commands
* `ssh [-p port] [-i key] [-l user] [user@]host [command...]`: interactive (pty) or one command, exit
  status = remote exit status (255 = error). `~.` at the start of a line disconnects.
* `sshd start [port] | stop | status`.
* `ssh-keygen [-f file] [-F] [-y]`: create (default `/sd/system/ssh/id_ed25519`, `-F` overwrites) or print
  the public key line (`-y`). Put that line into `~/.ssh/authorized_keys` on the server.

## Tests
* Host (macOS, needs `ssh`, `ssh-keygen`, `/usr/sbin/sshd`): `tests/host/ssh/run.sh` (`SANITIZE=1` for
  ASan/UBSan) runs 62 checks:
  * Unit tests.
  * OpenSSH client -> our server: password, wrong password, pubkey, 20 MB down / 8 MB up with hash check,
    aes-ctr + hmac (+etm), rekey both ways, strict KEX, pty + exit status, 4 parallel sessions,
    ControlMaster.
  * Our client -> our server: TOFU, changed key refused, ask_password, rekey, pty size, raw no-pty output.
  * Our client -> real OpenSSH `sshd` (unprivileged, port 22923): exec, 12 MB with rekey every 1 MB,
    upload, stderr, pty.
* Emulator (`czrun --net`): see `build/ssh/emu/run_emu.sh` for a full script. It checks:
  * OpenSSH -> guest: pubkey, exit status, 3 MB byte-exact download, pty shell, 80 KB paste, sshd
    stop/start.
  * Guest `ssh` -> `host_sshd` and -> OpenSSH sshd through `10.0.2.2`: host key prompt, password,
    interactive shell and exit status.
  * `ssh-keygen`, and the host key surviving a reboot.
* SFTP and scp: `tests/host/ssh/run.sh` (OpenSSH `sftp` and `scp` in both modes against `host_sshd -S
  <sandbox>`: pwd, `ls -l`, 3 MB put/get with hash check, mkdir/rename/rm/rmdir, `df` (statvfs), a missing file,
  recursive scp) and `tests/integration/test_net.py` `ssh.sftp` (OpenSSH against the guest: 700 KB put/get,
  rename, scp in SFTP and classic mode, files checked on the guest).
* On the device (run 38 in docs/HW_BRINGUP.md): OpenSSH `sftp` put/get of 2 MB in 3.8 s and `scp` (both
  modes) up and down in about 3.6 s over WiFi, hashes intact; `cardputer.local` and the `_sftp-ssh._tcp`
  announcement seen from macOS.

  Quick manual check: `python3 tools/emu/czrun.py -k build/ssh/kernel8.img --net --net-link-up` then
  `ssh -p 2222 user@127.0.0.1` (password `cardputer`). czrun picks a free port and prints it when 2222 is busy.
  The shell agent's `tests/host/shell/run.sh emu ssh` passes as well.

## Limitations / TODO
* Only ed25519 keys; encrypted private keys are not supported (`-CZ_ENOSYS`). No agent, no port forwarding,
  no X11. SFTP has no symlinks, ownership or permissions (FAT). No `@cert-authority`/hashed known_hosts entries (ignored).
* Exec without a pty has no stdin EOF for the shell (commands cannot read stdin until EOF).
* The no-pty CR stripping is lossy for output that really contains "\r\n" until the shell offers raw output
  (`docs/requests/ssh.md`).
