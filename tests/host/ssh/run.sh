#!/bin/bash
# Host tests for net/ssh (macOS / Linux with OpenSSH installed).
#   tests/host/ssh/run.sh            build + unit tests + interop tests
#   SANITIZE=1 tests/host/ssh/run.sh with AddressSanitizer/UBSan
#   CZSSH_PORT=23000 ...             base TCP port (uses PORT..PORT+4)
# Interop matrix:
#   OpenSSH ssh  -> our server   (exec, pty shell, password+publickey, big
#                                 transfers both ways, aes/etm ciphers,
#                                 client- and server-initiated rekey, strict kex,
#                                 concurrent sessions, auth failures)
#   our client   -> our server   (same, plus known_hosts TOFU / mismatch)
#   OpenSSH sftp / scp (SFTP and classic -O) -> our server's SFTP subsystem
#                                 and scp -t/-f, in a sandbox directory
#   our client   -> OpenSSH sshd (unprivileged, temp config; skipped if it
#                                 cannot start)
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${CZ_TEST_OUT:-$ROOT/build/ssh/host}
P=${CZSSH_PORT:-22922}
P_REKEY=$((P + 2)); P_OSSH=$((P + 1))
"$HERE/build.sh" || exit 1
B=$OUT
T=$(mktemp -d "${TMPDIR:-/tmp}/czssh-test.XXXXXX")
PIDS=""
cleanup() { for p in $PIDS; do kill "$p" 2>/dev/null; done; rm -rf "$T"; }
trap cleanup EXIT
FAILS=0; PASSES=0
pass() { PASSES=$((PASSES + 1)); echo "  ok   $1"; }
fail() { FAILS=$((FAILS + 1)); echo "  FAIL $1"; }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1 (got '$2', want '$3')"; fi; }
TO="timeout 60"
command -v timeout >/dev/null || TO=""

pattern_sha() {  # sha256 of the server's `big N` output
    python3 -I -c '
import hashlib,sys
n=int(sys.argv[1]); h=hashlib.sha256(); done=0; i=0
tail=b" ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789\n"
while done<n:
    l=(b"%08x"%i)+tail; l=l[:n-done]; h.update(l); done+=len(l); i+=1
print(h.hexdigest())' "$1"
}
sha_of() { shasum -a 256 "$1" | cut -d' ' -f1; }

echo "== unit tests"
"$B/unit" && pass "unit" || fail "unit"
ssh-keygen -q -t ed25519 -N '' -C okey -f "$T/okey"
check "pubkey line == ssh-keygen -y" "$("$B/unit" pub "$T/okey")" "$(ssh-keygen -y -f "$T/okey")"
check "fingerprint == ssh-keygen -l" "$("$B/unit" fp "$T/okey")" "$(ssh-keygen -lf "$T/okey.pub" | cut -d' ' -f2)"
"$B/unit" gen "$T/ourkey" >/dev/null
check "ssh-keygen reads our key" "$(ssh-keygen -y -f "$T/ourkey" | cut -d' ' -f1-2)" "$(cut -d' ' -f1-2 "$T/ourkey.pub")"

echo "== servers"
mkdir -p "$T/srv" "$T/srv2" "$T/cli"
cat "$T/okey.pub" > "$T/srv/authorized_keys"
CZSSH_DIR="$T/cli" "$B/unit" gen "$T/cli/id_ed25519" >> "$T/srv/authorized_keys"
cp "$T/srv/authorized_keys" "$T/srv2/"
"$B/host_sshd" -p $P -d "$T/srv" -P secret -v > "$T/srv.log" 2>&1 & PIDS="$PIDS $!"
"$B/host_sshd" -p $P_REKEY -d "$T/srv2" -P secret -R 300000 > "$T/srv2.log" 2>&1 & PIDS="$PIDS $!"
sleep 0.5
grep -q "(new)" "$T/srv.log" && pass "host key generated on first start" || fail "host key generation"
test -f "$T/srv/ssh_host_ed25519_key" && pass "host key saved" || fail "host key saved"

O=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o BatchMode=yes -o IdentitiesOnly=yes -o LogLevel=ERROR -i "$T/okey")
ossh() { $TO ssh -p $P "${O[@]}" "$@"; }

echo "== OpenSSH client -> our server"
check "exec + publickey" "$(ossh me@127.0.0.1 echo hello world)" "hello world"
ossh me@127.0.0.1 exit 7; check "exit status" "$?" "7"
ossh me@127.0.0.1 nosuchcmd >/dev/null; check "unknown command status" "$?" "127"
printf '#!/bin/sh\necho "$CZ_PW"\n' > "$T/askpass"; chmod +x "$T/askpass"
OPW=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o PubkeyAuthentication=no
     -o PreferredAuthentications=password -o NumberOfPasswordPrompts=1 -o LogLevel=ERROR)
check "password auth" "$(CZ_PW=secret SSH_ASKPASS="$T/askpass" SSH_ASKPASS_REQUIRE=force DISPLAY=:0 \
    $TO ssh -p $P "${OPW[@]}" anyone@127.0.0.1 echo pw-ok </dev/null 2>/dev/null)" "pw-ok"
CZ_PW=wrong SSH_ASKPASS="$T/askpass" SSH_ASKPASS_REQUIRE=force DISPLAY=:0 \
    $TO ssh -p $P "${OPW[@]}" anyone@127.0.0.1 echo bad </dev/null >/dev/null 2>&1
check "wrong password rejected" "$?" "255"
check "download 20 MB" "$(ossh me@127.0.0.1 big 20000000 | shasum -a 256 | cut -d' ' -f1)" "$(pattern_sha 20000000)"
head -c 8000000 /dev/urandom > "$T/up.bin"
check "upload 8 MB (window adjust)" "$(ossh me@127.0.0.1 sha < "$T/up.bin")" "$(sha_of "$T/up.bin") 8000000"
for c in "aes128-ctr hmac-sha2-256" "aes256-ctr hmac-sha2-256-etm@openssh.com" "aes128-ctr hmac-sha2-256-etm@openssh.com"; do
    set -- $c
    check "cipher $1 / $2" "$(ossh -c $1 -m $2 me@127.0.0.1 big 3000000 | shasum -a 256 | cut -d' ' -f1)" "$(pattern_sha 3000000)"
    check "cipher $1 / $2 upload" "$(ossh -c $1 -m $2 me@127.0.0.1 sha < "$T/up.bin")" "$(sha_of "$T/up.bin") 8000000"
done
ossh -v -o RekeyLimit=1M me@127.0.0.1 big 10000000 2> "$T/rk.log" | shasum -a 256 | cut -d' ' -f1 > "$T/rk.sha"
check "client rekey (RekeyLimit=1M) download" "$(cat "$T/rk.sha")" "$(pattern_sha 10000000)"
n=$(grep -c "SSH2_MSG_NEWKEYS received" "$T/rk.log"); [ "$n" -ge 3 ] && pass "client rekeyed $((n - 1)) times" || fail "client rekey count $n"
check "client rekey upload" "$(ossh -o RekeyLimit=1M me@127.0.0.1 sha < "$T/up.bin")" "$(sha_of "$T/up.bin") 8000000"
$TO ssh -p $P_REKEY "${O[@]}" -v me@127.0.0.1 big 6000000 2> "$T/srk.log" | shasum -a 256 | cut -d' ' -f1 > "$T/srk.sha"
check "server-initiated rekey download" "$(cat "$T/srk.sha")" "$(pattern_sha 6000000)"
n=$(grep -c "SSH2_MSG_NEWKEYS received" "$T/srk.log"); [ "$n" -ge 5 ] && pass "server rekeyed $n times" || fail "server rekey count $n"
check "server-initiated rekey upload" "$($TO ssh -p $P_REKEY "${O[@]}" me@127.0.0.1 sha < "$T/up.bin")" "$(sha_of "$T/up.bin") 8000000"
ossh -vvv me@127.0.0.1 true 2> "$T/strict.log"
grep -q "kex_choose_conf: will use strict KEX ordering\|strict KEX" "$T/strict.log" && pass "strict kex negotiated" || fail "strict kex"
grep -q "server-sig-algs=<ssh-ed25519>" "$T/strict.log" && pass "ext-info server-sig-algs" || fail "ext-info"
out=$(printf 'echo hi there\nsize\nexit 3\n' | ossh -tt me@127.0.0.1 2>/dev/null); st=$?
echo "$out" | grep -q "hi there" && pass "pty shell output" || fail "pty shell output: $out"
echo "$out" | grep -q "czsh\$ " && pass "pty shell prompt" || fail "pty shell prompt"
echo "$out" | grep -q $'hi there\r$' && pass "pty onlcr (\\r\\n)" || fail "pty onlcr"
check "pty shell exit status" "$st" "3"
JOBS=""
for i in 1 2 3 4; do (ossh me@127.0.0.1 big 4000000 | shasum -a 256 | cut -d' ' -f1 > "$T/par$i") & JOBS="$JOBS $!"; done
wait $JOBS
ok=1; want=$(pattern_sha 4000000); for i in 1 2 3 4; do [ "$(cat "$T/par$i")" = "$want" ] || ok=0; done
[ $ok = 1 ] && pass "4 concurrent sessions" || fail "concurrent sessions"
ossh -o ControlMaster=yes -o ControlPath="$T/cm" -o ControlPersist=5 me@127.0.0.1 true </dev/null >/dev/null 2>&1
check "multiplexed channel 1" "$(ossh -o ControlPath="$T/cm" me@127.0.0.1 echo mux1)" "mux1"
check "multiplexed channel 2" "$(ossh -o ControlPath="$T/cm" me@127.0.0.1 echo mux2)" "mux2"
ossh -o ControlPath="$T/cm" -O exit me@127.0.0.1 2>/dev/null

echo "== our client -> our server"
export CZSSH_DIR="$T/cli"
cs() { $TO "$B/host_ssh" -p $P "$@"; }
check "exec + publickey (id_ed25519)" "$(cs me@127.0.0.1 echo hi 2>/dev/null)" "hi"
grep -q "^\[127.0.0.1\]:$P ssh-ed25519 " "$T/cli/known_hosts" && pass "known_hosts TOFU entry" || fail "known_hosts entry"
cs me@127.0.0.1 exit 9 2>/dev/null; check "exit status" "$?" "9"
mv "$T/cli/id_ed25519" "$T/cli/id_off"
check "password auth" "$(cs -P secret me@127.0.0.1 echo pw 2>/dev/null)" "pw"
check "password via ask_password" "$(CZSSH_ASKPASS=secret cs me@127.0.0.1 echo ask 2>/dev/null)" "ask"
cs -P wrong me@127.0.0.1 echo x >/dev/null 2>&1; check "wrong password" "$?" "255"
mv "$T/cli/id_off" "$T/cli/id_ed25519"
check "download 20 MB" "$(cs me@127.0.0.1 big 20000000 2>/dev/null | shasum -a 256 | cut -d' ' -f1)" "$(pattern_sha 20000000)"
check "upload 8 MB" "$(cs me@127.0.0.1 sha < "$T/up.bin" 2>/dev/null)" "$(sha_of "$T/up.bin") 8000000"
check "echo 8 MB both ways" "$(cs me@127.0.0.1 cat < "$T/up.bin" 2>/dev/null | shasum -a 256 | cut -d' ' -f1)" "$(sha_of "$T/up.bin")"
check "client-initiated rekey (300 KB)" "$(cs -R 300000 me@127.0.0.1 big 5000000 2>/dev/null | shasum -a 256 | cut -d' ' -f1)" "$(pattern_sha 5000000)"
check "client rekey upload" "$(cs -R 300000 me@127.0.0.1 sha < "$T/up.bin" 2>/dev/null)" "$(sha_of "$T/up.bin") 8000000"
check "both sides rekey (echo 8 MB)" "$($TO "$B/host_ssh" -p $P_REKEY -R 250000 me@127.0.0.1 cat < "$T/up.bin" 2>/dev/null | shasum -a 256 | cut -d' ' -f1)" "$(sha_of "$T/up.bin")"
out=$(printf 'echo pty works\nsize\nexit 5\n' | cs -c 100 me@127.0.0.1 2>/dev/null); st=$?
echo "$out" | grep -q $'pty works\r' && pass "pty shell" || fail "pty shell: $out"
echo "$out" | grep -q "100x20" && pass "pty size" || fail "pty size: $out"
check "pty shell exit status" "$st" "5"
# host key change -> refused; srv3 also mimics the device shell (-C: LF -> CR LF)
mkdir -p "$T/srv3"; cp "$T/srv/authorized_keys" "$T/srv3/"
"$B/host_sshd" -p $((P + 3)) -d "$T/srv3" -C > "$T/srv3.log" 2>&1 & PIDS="$PIDS $!"; sleep 0.3
check "no-pty exec output is raw (CR LF undone)" "$($TO ssh -p $((P + 3)) "${O[@]}" me@127.0.0.1 big 3000000 | shasum -a 256 | cut -d' ' -f1)" "$(pattern_sha 3000000)"
out=$(printf 'echo crlf\nexit\n' | $TO ssh -tt -p $((P + 3)) "${O[@]}" me@127.0.0.1 2>/dev/null)
echo "$out" | grep -q $'crlf\r$' && pass "pty output keeps CR LF" || fail "pty CR LF: $out"
sed "s/\[127.0.0.1\]:$P /[127.0.0.1]:$((P + 3)) /" "$T/cli/known_hosts" >> "$T/cli/known_hosts"
err=$(cs -p $((P + 3)) me@127.0.0.1 echo x 2>&1 >/dev/null); st=$?
echo "$err" | grep -q "HOST KEY CHANGED" && [ $st = 255 ] && pass "changed host key refused" || fail "host key change: $err"

echo "== our client -> OpenSSH sshd"
S="$T/osshd"; mkdir -p "$S"
ssh-keygen -q -t ed25519 -N '' -f "$S/host_ed25519"
cat > "$S/sshd_config" <<EOC
Port $P_OSSH
ListenAddress 127.0.0.1
HostKey $S/host_ed25519
AuthorizedKeysFile $T/srv/authorized_keys
PidFile $S/sshd.pid
UsePAM no
StrictModes no
PasswordAuthentication no
KbdInteractiveAuthentication no
RekeyLimit 1M
EOC
SSHD=${SSHD:-/usr/sbin/sshd}
"$SSHD" -D -e -f "$S/sshd_config" > "$S/sshd.log" 2>&1 & SPID=$!; PIDS="$PIDS $SPID"; sleep 1
if kill -0 $SPID 2>/dev/null; then
    os() { $TO "$B/host_ssh" -p $P_OSSH "$@"; }
    check "exec" "$(os "$USER@127.0.0.1" echo hello openssh 2>/dev/null)" "hello openssh"
    os "$USER@127.0.0.1" 'exit 6' 2>/dev/null; check "exit status" "$?" "6"
    head -c 12000000 /dev/urandom > "$T/big.bin"
    check "download 12 MB (server rekeys every 1M)" "$(os "$USER@127.0.0.1" cat "$T/big.bin" 2>/dev/null | shasum -a 256 | cut -d' ' -f1)" "$(sha_of "$T/big.bin")"
    check "upload 8 MB" "$(os "$USER@127.0.0.1" 'shasum -a 256 | cut -c1-64' < "$T/up.bin" 2>/dev/null)" "$(sha_of "$T/up.bin")"
    check "client rekey + echo 8 MB" "$(os -R 500000 "$USER@127.0.0.1" cat < "$T/up.bin" 2>/dev/null | shasum -a 256 | cut -d' ' -f1)" "$(sha_of "$T/up.bin")"
    check "stderr is forwarded" "$(os "$USER@127.0.0.1" 'echo err >&2' 2>/dev/null)" "err"
    out=$(printf 'echo interactive $((6*7))\nexit 4\n' | os "$USER@127.0.0.1" 2>/dev/null); st=$?
    echo "$out" | grep -q "interactive 42" && pass "pty shell" || fail "pty shell: $out"
    check "pty shell exit status" "$st" "4"
else
    echo "  skip OpenSSH sshd could not start: $(tail -3 "$S/sshd.log")"
fi

echo "== SFTP and scp (OpenSSH clients -> our server, -S sandbox)"
P_SFTP=$((P + 4))
mkdir -p "$T/srv4" "$T/root/sub"
cp "$T/srv/authorized_keys" "$T/srv4/"
"$B/host_sshd" -p $P_SFTP -d "$T/srv4" -P secret -S "$T/root" > "$T/srv4.log" 2>&1 & PIDS="$PIDS $!"
sleep 0.5
printf 'hello sftp\n' > "$T/root/hello.txt"
head -c 3000000 /dev/urandom > "$T/m3.bin"
SO=(-P $P_SFTP "${O[@]}")
sftpb() { $TO sftp "${SO[@]}" -b - me@127.0.0.1 2>&1; }
out=$(printf 'pwd\nls -l\n' | sftpb)
echo "$out" | grep -q "Remote working directory: /$" && pass "sftp pwd = /" || fail "sftp pwd: $out"
echo "$out" | grep -q "hello.txt" && echo "$out" | grep -q "^d.* sub$" && pass "sftp ls -l" || fail "sftp ls: $out"
out=$(printf 'put %s /up.bin\nget /up.bin %s\n' "$T/m3.bin" "$T/m3.back" | sftpb)
check "sftp put 3 MB" "$(sha_of "$T/root/up.bin")" "$(sha_of "$T/m3.bin")"
check "sftp get 3 MB" "$(sha_of "$T/m3.back")" "$(sha_of "$T/m3.bin")"
out=$(printf 'mkdir d1\nrename up.bin d1/moved.bin\nls d1\nrm hello.txt\nrmdir sub\ndf\n' | sftpb)
[ -f "$T/root/d1/moved.bin" ] && [ ! -e "$T/root/up.bin" ] && pass "sftp mkdir + rename" || fail "sftp rename: $out"
[ ! -e "$T/root/hello.txt" ] && [ ! -e "$T/root/sub" ] && pass "sftp rm + rmdir" || fail "sftp rm: $out"
echo "$out" | grep -q "Avail" && pass "sftp df (statvfs@openssh.com)" || fail "sftp df: $out"
out=$(printf 'get /nonexistent %s/x\n' "$T" | sftpb); st=$?
[ $st != 0 ] && echo "$out" | grep -qi "not found\|no such file" && pass "sftp missing file is an error" || fail "sftp missing: $st $out"
out=$(printf 'cd ..\ncd ..\npwd\nput %s ../../escape.bin\n' "$T/m3.bin" | sftpb)
[ ! -e "$T/escape.bin" ] && [ -f "$T/root/escape.bin" ] && pass "sftp cannot leave the root" || fail "sftp escape: $out"
printf 'resume me' > "$T/small.txt"
out=$(printf 'put %s /p.txt\nreput %s /p.txt\n' "$T/small.txt" "$T/small.txt" | sftpb)
check "sftp reput (append)" "$(cat "$T/root/p.txt")" "resume me"
# scp: the SFTP protocol (default), then the classic one (-O)
OS=(-P $P_SFTP "${O[@]}")
mkdir -p "$T/tree/a/b"; printf 'one' > "$T/tree/1.txt"; printf 'two' > "$T/tree/a/b/2.txt"; cp "$T/m3.bin" "$T/tree/a/m3.bin"
$TO scp -q "${OS[@]}" "$T/m3.bin" me@127.0.0.1:/s.bin 2>/dev/null
check "scp upload (sftp mode)" "$(sha_of "$T/root/s.bin")" "$(sha_of "$T/m3.bin")"
for mode in "-O" ""; do
    name=${mode:+classic}; name=${name:-sftp}
    rm -rf "$T/root/tree" "$T/back_$name"
    $TO scp -q $mode -r "${OS[@]}" "$T/tree" me@127.0.0.1:/ 2>/dev/null
    check "scp -r upload ($name)" "$(cat "$T/root/tree/a/b/2.txt" 2>/dev/null) $(sha_of "$T/root/tree/a/m3.bin" 2>/dev/null)" "two $(sha_of "$T/m3.bin")"
    $TO scp -q $mode -r "${OS[@]}" me@127.0.0.1:/tree "$T/back_$name" 2>/dev/null
    check "scp -r download ($name)" "$(cat "$T/back_$name/1.txt" 2>/dev/null) $(sha_of "$T/back_$name/a/m3.bin" 2>/dev/null)" "one $(sha_of "$T/m3.bin")"
done
$TO scp -q -O "${OS[@]}" "$T/m3.bin" me@127.0.0.1:/renamed.bin 2>/dev/null
check "scp -O upload to a new name" "$(sha_of "$T/root/renamed.bin")" "$(sha_of "$T/m3.bin")"
$TO scp -q -O "${OS[@]}" me@127.0.0.1:/renamed.bin "$T/r.back" 2>/dev/null
check "scp -O download" "$(sha_of "$T/r.back")" "$(sha_of "$T/m3.bin")"
out=$($TO scp -O "${OS[@]}" me@127.0.0.1:/missing.bin "$T/" 2>&1); st=$?
[ $st != 0 ] && echo "$out" | grep -q "No such file" && pass "scp -O missing file is an error" || fail "scp -O missing: $st $out"
out=$($TO scp -O "${OS[@]}" "$T/m3.bin" me@127.0.0.1:/nodir/x/ 2>&1); st=$?
[ $st != 0 ] && pass "scp -O into a missing directory fails" || fail "scp -O nodir: $st $out"

echo "== server log checks"
grep -q "failed password" "$T/srv.log" && pass "failed auth logged" || fail "failed auth log"
if [ -n "${SANITIZE:-}" ]; then grep -q "ERROR: AddressSanitizer" "$T"/*.log && fail "asan errors" || pass "no asan errors"; fi
echo
echo "ssh host tests: $PASSES passed, $FAILS failed"
[ $FAILS = 0 ]
