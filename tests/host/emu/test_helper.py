#!/usr/bin/env python3
"""Integration test of emu/build/czhelper without QEMU: this script plays the
guest side of the PV ABI (include/cz/pv.h) on a shared RAM file.

  net : DHCP DISCOVER/OFFER/REQUEST/ACK through libslirp, ARP for the gateway,
        ICMP echo to 10.0.2.2, host -> guest TCP port forward with a tiny TCP
        responder (data both ways), link gating (no frames while link down)
  wifi: scan (3 APs), wrong password -> -CZ_EAUTH, unknown SSID -> -CZ_ENOENT,
        open network, WPA2 connect -> CONNECTED + link_up, disconnect
  bt  : HCI Reset -> Command Complete (stub or emu/sim/bt simulator)
Exit status 0 = all passed.
"""
import os
import random
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
HELPER = os.environ.get("CZHELPER", os.path.join(REPO, "emu", "build", "czhelper"))
PV_BASE, PV_SIZE = 0x1B000000, 0x01000000
OFF_NET, OFF_WIFI, OFF_BT = 0x4000, 0x5000, 0x6000
OFF_NET_RX, OFF_NET_TX, OFF_BT_H2G, OFF_BT_G2H = 0x200000, 0x220000, 0x240000, 0x250000
GUEST_IP = bytes([10, 0, 2, 15])
GW_IP = bytes([10, 0, 2, 2])

failures = []


def check(cond, what):
    print(("PASS " if cond else "FAIL ") + what, flush=True)
    if not cond:
        failures.append(what)


def csum(data):
    if len(data) % 2:
        data += b"\0"
    s = sum(struct.unpack("!%dH" % (len(data) // 2), data))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return (~s) & 0xFFFF


class Guest:
    def __init__(self, mm):
        self.mm = mm
        self.mac = bytes(mm[OFF_NET + 4: OFF_NET + 10])

    def u32(self, off, val=None):
        if val is None:
            return struct.unpack_from("<I", self.mm, off)[0]
        struct.pack_into("<I", self.mm, off, val & 0xFFFFFFFF)

    def send(self, frame):
        head, tail = self.u32(OFF_NET + 28), self.u32(OFF_NET + 32)
        slots, ssize = self.u32(OFF_NET + 36), self.u32(OFF_NET + 40)
        assert (head - tail) & 0xFFFFFFFF < slots, "tx ring full"
        off = OFF_NET_TX + (head % slots) * ssize
        struct.pack_into("<I", self.mm, off, len(frame))
        self.mm[off + 4: off + 4 + len(frame)] = frame
        self.u32(OFF_NET + 28, head + 1)

    def recv_all(self):
        out = []
        head, tail = self.u32(OFF_NET + 12), self.u32(OFF_NET + 16)
        slots, ssize = self.u32(OFF_NET + 20), self.u32(OFF_NET + 24)
        while tail != head:
            off = OFF_NET_RX + (tail % slots) * ssize
            ln = struct.unpack_from("<I", self.mm, off)[0]
            out.append(bytes(self.mm[off + 4: off + 4 + ln]))
            tail = (tail + 1) & 0xFFFFFFFF
            self.u32(OFF_NET + 16, tail)
        return out

    def wait_frame(self, pred, timeout=3.0):
        t0 = time.time()
        while time.time() - t0 < timeout:
            for f in self.recv_all():
                r = pred(f)
                if r:
                    return r
            time.sleep(0.005)
        return None

    # ---- frame builders ----------------------------------------------------
    def eth(self, dst, et, payload):
        return dst + self.mac + struct.pack("!H", et) + payload

    def ip(self, src, dst, proto, payload):
        hdr = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), random.randint(0, 65535), 0, 64, proto, 0,
                          src, dst)
        hdr = hdr[:10] + struct.pack("!H", csum(hdr)) + hdr[12:]
        return hdr + payload

    def dhcp(self, msgtype, xid, extra=b""):
        bootp = struct.pack("!BBBBIHH4s4s4s4s16s64s128sI", 1, 1, 6, 0, xid, 0, 0x8000, b"\0" * 4, b"\0" * 4,
                            b"\0" * 4, b"\0" * 4, self.mac + b"\0" * 10, b"\0" * 64, b"\0" * 128, 0x63825363)
        bootp += bytes([53, 1, msgtype]) + extra + bytes([255])
        udp = struct.pack("!HHHH", 68, 67, 8 + len(bootp), 0) + bootp
        return self.eth(b"\xff" * 6, 0x0800, self.ip(b"\0" * 4, b"\xff" * 4, 17, udp))

    def tcp(self, dst_mac, sport, dport, seq, ack, flags, data=b""):
        hdr = struct.pack("!HHIIBBHHH", sport, dport, seq, ack, 5 << 4, flags, 65535, 0, 0)
        pseudo = GUEST_IP + GW_IP + struct.pack("!BBH", 0, 6, len(hdr) + len(data))
        c = csum(pseudo + hdr + data)
        hdr = hdr[:16] + struct.pack("!H", c) + hdr[18:]
        return self.eth(dst_mac, 0x0800, self.ip(GUEST_IP, GW_IP, 6, hdr + data))


def parse_ip(f):
    if len(f) < 34 or f[12:14] != b"\x08\x00":
        return None
    ihl = (f[14] & 15) * 4
    total = struct.unpack("!H", f[16:18])[0]          # frames may carry Ethernet padding
    return f[14 + 9], f[14 + 12:14 + 16], f[14 + 16:14 + 20], f[14 + ihl:14 + total]


def dhcp_type(f):
    p = parse_ip(f)
    if not p or p[0] != 17 or len(p[3]) < 248:
        return None
    udp = p[3]
    if struct.unpack("!H", udp[0:2])[0] != 67:
        return None
    bootp = udp[8:]
    yiaddr = bootp[16:20]
    opts = bootp[240:]
    i = 0
    while i + 1 < len(opts):
        if opts[i] == 0:
            i += 1
            continue
        if opts[i] == 255:
            break
        if opts[i] == 53:
            return opts[i + 2], yiaddr, f[6:12]
        i += 2 + opts[i + 1]
    return None


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def test_net(g, fwd_port, gport):
    # link is down: nothing must pass
    g.u32(OFF_NET + 0, 0)
    g.recv_all()
    g.send(g.dhcp(1, 0x1234))
    check(g.wait_frame(lambda f: dhcp_type(f), 0.5) is None, "net: link down -> no DHCP reply")
    g.u32(OFF_NET + 0, 1)

    xid = random.randint(1, 1 << 30)
    g.send(g.dhcp(1, xid))
    r = g.wait_frame(lambda f: dhcp_type(f) if dhcp_type(f) and dhcp_type(f)[0] == 2 else None)
    check(r is not None and r[1] == GUEST_IP, "net: DHCP OFFER 10.0.2.15")
    gw_mac = r[2] if r else b"\x52\x55\x0a\x00\x02\x02"
    g.send(g.dhcp(3, xid, bytes([50, 4]) + GUEST_IP + bytes([54, 4]) + GW_IP))
    r = g.wait_frame(lambda f: dhcp_type(f) if dhcp_type(f) and dhcp_type(f)[0] == 5 else None)
    check(r is not None and r[1] == GUEST_IP, "net: DHCP ACK 10.0.2.15")

    arp = struct.pack("!HHBBH6s4s6s4s", 1, 0x0800, 6, 4, 1, g.mac, GUEST_IP, b"\0" * 6, GW_IP)
    g.send(g.eth(b"\xff" * 6, 0x0806, arp))
    r = g.wait_frame(lambda f: f[6:12] if f[12:14] == b"\x08\x06" and f[20:22] == b"\x00\x02" and
                     f[28:32] == GW_IP else None)
    check(r is not None, "net: ARP 10.0.2.2 is-at %s" % (r.hex(":") if r else "?"))
    if r:
        gw_mac = r

    icmp = struct.pack("!BBHHH", 8, 0, 0, 0x4242, 1) + b"cardputer-ping"
    icmp = icmp[:2] + struct.pack("!H", csum(icmp)) + icmp[4:]
    g.send(g.eth(gw_mac, 0x0800, g.ip(GUEST_IP, GW_IP, 1, icmp)))
    r = g.wait_frame(lambda f: parse_ip(f) if parse_ip(f) and parse_ip(f)[0] == 1 and parse_ip(f)[3][0] == 0 else None)
    check(r is not None and r[3].endswith(b"cardputer-ping"), "net: ping 10.0.2.2 -> echo reply")

    # host -> guest TCP forward: host connects to 127.0.0.1:fwd_port, guest is a tiny TCP responder
    got = {}

    def host_client():
        try:
            c = socket.create_connection(("127.0.0.1", fwd_port), timeout=5)
            c.sendall(b"hello guest\n")
            got["reply"] = c.recv(100)
            c.close()
        except OSError as ex:
            got["err"] = str(ex)

    th = threading.Thread(target=host_client)
    th.start()

    def is_syn(f):
        p = parse_ip(f)
        if p and p[0] == 6:
            sport, dport, seq = struct.unpack("!HHI", p[3][:8])
            if dport == gport and p[3][13] & 0x02:
                return sport, seq
        return None

    syn = g.wait_frame(is_syn)
    check(syn is not None, "net: host connect -> TCP SYN to guest :%d" % gport)
    if syn:
        sport, rseq = syn
        myseq = 5000
        g.send(g.tcp(gw_mac, gport, sport, myseq, rseq + 1, 0x12))   # SYN-ACK

        def data_seg(f):
            p = parse_ip(f)
            if p and p[0] == 6:
                tcph = p[3]
                off = (tcph[12] >> 4) * 4
                payload = tcph[off:]
                if struct.unpack("!H", tcph[2:4])[0] == gport and payload:
                    return struct.unpack("!I", tcph[4:8])[0], payload
            return None

        d = g.wait_frame(data_seg)
        check(d is not None and d[1] == b"hello guest\n", "net: host -> guest data through forward")
        if d:
            seq, payload = d
            g.send(g.tcp(gw_mac, gport, sport, myseq + 1, seq + len(payload), 0x18, b"hello host\n"))
    th.join(6)
    check(got.get("reply") == b"hello host\n", "net: guest -> host data through forward (%r)" % got)


def wifi_cmd(g, cmd, ssid=b"", pw=b"", timeout=4.0):
    w = OFF_WIFI
    g.mm[w + 16: w + 16 + 33] = ssid.ljust(33, b"\0")
    g.mm[w + 49: w + 49 + 64] = pw.ljust(64, b"\0")
    g.u32(w + 0, cmd)
    seq = (g.u32(w + 4) + 1) & 0xFFFFFFFF
    g.u32(w + 4, seq)
    t0 = time.time()
    while time.time() - t0 < timeout:
        if g.u32(w + 8) == seq:
            return struct.unpack_from("<i", g.mm, w + 12)[0]
        time.sleep(0.01)
    return None


def wifi_state(g):
    return g.u32(OFF_WIFI + 120)


def test_wifi(g):
    w = OFF_WIFI
    g.u32(OFF_NET + 0, 0)
    st = wifi_cmd(g, 1)
    n = g.u32(w + 128)
    aps = []
    for i in range(n):
        off = w + 132 + i * 46   # sizeof(struct czpv_wifi_ap) == 46
        ssid = bytes(g.mm[off:off + 33]).split(b"\0")[0].decode()
        rssi = struct.unpack_from("<b", g.mm, off + 39)[0]
        sec = g.mm[off + 41]
        aps.append((ssid, rssi, sec))
    check(st == 0 and [a[0] for a in aps] == ["CardputerNet", "CafeFree", "Neighbor-5G"],
          "wifi: scan -> %s" % aps)
    check(len(aps) == 3 and aps[0][2] == 3 and aps[1][2] == 0 and aps[2][1] < -78, "wifi: security/rssi fields")
    st = wifi_cmd(g, 2, b"CardputerNet", b"wrong")
    check(st == -201 and wifi_state(g) == 4 and g.u32(OFF_NET) == 0, "wifi: wrong password -> -CZ_EAUTH, FAILED")
    st = wifi_cmd(g, 2, b"NoSuchNet", b"")
    check(st == -2 and wifi_state(g) == 4, "wifi: unknown SSID -> -CZ_ENOENT")
    st = wifi_cmd(g, 2, b"CafeFree", b"")
    check(st == 0 and wifi_state(g) == 3 and g.u32(OFF_NET) == 1, "wifi: open network connects, link up")
    st = wifi_cmd(g, 2, b"CardputerNet", b"cardputer")
    rssi = struct.unpack_from("<i", g.mm, w + 124)[0]
    check(st == 0 and wifi_state(g) == 3 and g.u32(OFF_NET) == 1 and -55 < rssi < -40,
          "wifi: CardputerNet/cardputer -> CONNECTED rssi %d, link up" % rssi)
    st = wifi_cmd(g, 1)
    check(st == 0 and wifi_state(g) == 3, "wifi: scan while connected keeps CONNECTED")
    st = wifi_cmd(g, 3)
    check(st == 0 and wifi_state(g) == 0 and g.u32(OFF_NET) == 0, "wifi: disconnect -> IDLE, link down")
    st = wifi_cmd(g, 4)
    check(st == 0, "wifi: powersave ack")
    # control channel (stdin): AP off the air and back
    st = wifi_cmd(g, 2, b"CafeFree", b"")
    g.helper.stdin.write(b"ap_down CafeFree\n")
    g.helper.stdin.flush()
    t0 = time.time()
    while time.time() - t0 < 2 and g.u32(OFF_NET) == 1:
        time.sleep(0.01)
    check(st == 0 and g.u32(OFF_NET) == 0 and wifi_state(g) == 0, "wifi: ap_down -> link lost, IDLE")
    st = wifi_cmd(g, 1)
    names = [bytes(g.mm[w + 132 + i * 46: w + 132 + i * 46 + 33]).split(b"\0")[0] for i in range(g.u32(w + 128))]
    check(st == 0 and b"CafeFree" not in names and len(names) == 2, "wifi: AP off the air not scanned (%s)" % names)
    st = wifi_cmd(g, 2, b"CafeFree", b"")
    check(st == -2, "wifi: connect to AP off the air -> -CZ_ENOENT")
    g.helper.stdin.write(b"ap_up CafeFree\n")
    g.helper.stdin.flush()
    time.sleep(0.1)
    st = wifi_cmd(g, 2, b"CafeFree", b"")
    check(st == 0 and g.u32(OFF_NET) == 1, "wifi: ap_up -> connect works again")
    st = wifi_cmd(g, 3)


def test_bt(g):
    b = OFF_BT
    size = g.u32(b + 32 + 8)
    check(size == 0x10000, "bt: ring sizes initialised")
    cmd = bytes([0x01, 0x03, 0x0C, 0x00])   # HCI Reset

    def send_and_read(wait):
        head = g.u32(b + 32)
        for i, c in enumerate(cmd):
            g.mm[OFF_BT_G2H + (head + i) % size] = c
        g.u32(b + 32, head + len(cmd))
        t0 = time.time()
        data = b""
        while time.time() - t0 < wait and len(data) < 7:
            h, t = g.u32(b + 16), g.u32(b + 20)
            while t != h:
                data += bytes([g.mm[OFF_BT_H2G + t % size]])
                t += 1
            g.u32(b + 20, t)
            time.sleep(0.01)
        return data

    data = send_and_read(0.5)                # controller not powered: ignored
    check(data == b"" and g.u32(b + 32 + 4) == g.u32(b + 32), "bt: powered=0 -> input discarded, no output")
    g.u32(b, 1)                              # guest powers the controller on
    time.sleep(0.05)
    data = send_and_read(2)
    check(data[:7] == bytes([0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00]), "bt: HCI Reset -> Command Complete (%s)"
          % data.hex())


def main():
    if not os.path.exists(HELPER):
        print("czhelper missing: run emu/build.sh (or cmake -S emu -B emu/build && cmake --build emu/build)")
        return 1
    tmp = tempfile.mkdtemp(prefix="czhelper-test-", dir=os.path.join(REPO, "build"))
    shm = os.path.join(tmp, "ram.shm")
    with open(shm, "wb") as f:
        f.truncate(512 << 20)
    fd = os.open(shm, os.O_RDWR)
    import mmap
    mm = mmap.mmap(fd, PV_SIZE, offset=PV_BASE)
    os.close(fd)
    struct.pack_into("<III", mm, 0, 0x56505A43, 1, 0xC7)   # as czrun writes it
    fwd_port, gport = free_port(), 7777
    helper = subprocess.Popen([HELPER, "--shm", shm, "--trace-net", "--ssh-port", "0",
                               "--hostfwd", "tcp:127.0.0.1:%d-:%d" % (fwd_port, gport)],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.PIPE)
    log = []
    threading.Thread(target=lambda: [log.append(l.decode()) for l in helper.stderr], daemon=True).start()
    ready = False
    t0 = time.time()
    while time.time() - t0 < 10:
        line = helper.stdout.readline().decode()
        if not line:
            break
        print("helper:", line.strip())
        if line.startswith("czhelper: ready"):
            ready = True
            break
    check(ready, "helper: ready")
    try:
        if ready:
            g = Guest(mm)
            g.helper = helper
            check(g.mac == bytes.fromhex("02435a000001"), "net: MAC %s in czpv_net" % g.mac.hex(":"))
            check(struct.unpack_from("<I", mm, 8)[0] & 0x38 == 0x38, "header: NET|WIFI|BT feature bits set")
            test_wifi(g)
            test_bt(g)
            test_net(g, fwd_port, gport)
    finally:
        helper.terminate()
        try:
            helper.wait(3)
        except subprocess.TimeoutExpired:
            helper.kill()
        mm.close()
        os.remove(shm)
        os.rmdir(tmp)
    trace = [l for l in log if " net " in l]
    print("helper trace (%d lines):" % len(trace))
    for l in trace[:14]:
        print("   ", l.rstrip())
    print("%d failure(s)" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
