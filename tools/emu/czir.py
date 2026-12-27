"""Simulated infrared for tools/emu/czrun.py (PV device czpv_ir of include/cz/pv.h).

The host is the remote control in front of the guest's receiver and sees what the guest's LED sends:
Infrared.sent is a list of (carrier Hz, duty %, [durations in us, mark first]).

Script commands (czrun):
  ir nec <addr> <cmd> [repeats]   one key press of an NEC remote (numbers as in C)
  ir raw <us> <us> ...            any durations, mark first
  ir loop on|off                  the receiver sees what the guest sends (a reflection)
"""
import struct

F_IR = 1 << 14
OFF_IR = 0xC000
MAX = 1024
RX, TX = OFF_IR + 32, OFF_IR + 32 + 4 * MAX


def nec(addr, cmd, repeats=0):
    """An NEC key press as durations: the frame, then `repeats` repeat frames every 108 ms."""
    v = addr | (addr ^ 0xFF) << 8 | cmd << 16 | (cmd ^ 0xFF) << 24
    d = [9000, 4500]
    for i in range(32):
        d += [560, 1690 if v >> i & 1 else 560]
    d += [560]
    total = sum(d)
    for _ in range(repeats):
        d += [108000 - total, 9000, 2250, 560]
        total = 11810
    return d


def received(d, stretch=60):
    """What a receiver module makes of it: longer marks, shorter spaces."""
    return [max(1, v + (stretch if i % 2 == 0 else -stretch)) for i, v in enumerate(d)]


class Infrared:
    def __init__(self, emu):
        self.emu = emu
        self.loop = False
        self.seq = 0
        self.sent = []

    def listening(self):
        return self.emu.u32(OFF_IR) == 1

    def send(self, d):
        """Durations into the guest's receiver; False when it is not listening."""
        if not self.listening() or len(d) > MAX:
            return False
        struct.pack_into(f"<{len(d)}I", self.emu.mm, RX, *d)
        self.emu.u32(OFF_IR + 8, len(d))
        self.emu.u32(OFF_IR + 4, self.emu.u32(OFF_IR + 4) + 1)
        return True

    def tick(self):
        """Called every 10 ms by czrun's ticker thread: collect what the guest sent."""
        seq = self.emu.u32(OFF_IR + 12)
        if seq == self.seq:
            return
        self.seq = seq
        n, hz, duty = struct.unpack_from("<3I", self.emu.mm, OFF_IR + 16)
        if seq == 0 or n > MAX:
            return
        d = list(struct.unpack_from(f"<{n}I", self.emu.mm, TX))
        self.sent.append((hz, duty, d))
        print(f"\n[czrun] ir: guest sent {n} durations, {sum(d)} us, {hz} Hz")
        if self.loop:
            self.send(received(d))

    def script(self, rest):
        """`ir ...` script verbs.  Returns an error string or None."""
        words = rest.split()
        try:
            if words[:1] == ["loop"] and words[1:] in (["on"], ["off"]):
                self.loop = words[1] == "on"
                return None
            args = [int(w, 0) for w in words[1:]]
        except ValueError:
            return f"bad number in: {rest}"
        if words[:1] == ["nec"] and len(args) in (2, 3):
            d = received(nec(*args))
        elif words[:1] == ["raw"] and args:
            d = args
        else:
            return f"bad arguments: {rest}"
        return None if self.send(d) else "the guest is not listening"
