#!/usr/bin/env python3
"""QEMU end-to-end test runner for the Bluetooth PV transport.

Wraps tools/emu/czrun.py (same command line and script language) and serves
the PV Bluetooth rings (include/cz/pv.h struct czpv_bt) with the controller
simulator from emu/sim/bt, compiled to a shared library and driven through
ctypes - exactly what the native emulator bridge (emu/core/bt_service.c) does,
but without needing emu/build/czhelper.

  python3 tests/host/bt/qemu_bt.py -k build/bt/kernel8.img --timeout 60 \\
      --expect "BT SELFTEST PASSED"                        # kernel built with -D CZ_SELFTEST_BT
  python3 tests/host/bt/qemu_bt.py -k build/bt/kernel8.img --timeout 60 \\
      --run "wait boot complete; serial bt on\\n; wait bt on: ok; serial bt scan 4\\n; wait found 3"

Extra options: --sim-log (print simulator log lines), --wav-bt FILE (save the
audio the simulated headphones decoded from the guest's A2DP stream).
With --net, czhelper serves BT instead and this wrapper only adds nothing.
"""
import ctypes
import os
import subprocess
import sys
import threading
import time
import wave

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
import czrun  # noqa: E402

OFF_BT = 0x6000
OFF_BT_H2G, OFF_BT_G2H, RING = 0x240000, 0x250000, 0x10000
F_BT = 1 << 5


class SimStats(ctypes.Structure):
    _fields_ = [(n, ctypes.c_uint32) for n in (
        "cmds", "events", "acl_in", "acl_out", "unknown_cmds", "paired_mask", "connected_mask",
        "a2dp_state", "a2dp_packets", "a2dp_frames", "a2dp_bytes", "a2dp_bad", "sbc_rate",
        "sbc_channels", "sbc_bitpool", "pcm_frames")]


def build_sim():
    out = os.path.join(ROOT, "build", "bt", "host")
    os.makedirs(out, exist_ok=True)
    lib = os.path.join(out, "libbtsim.so")
    srcs = [os.path.join(ROOT, "emu", "sim", "bt", f) for f in ("bt_sim.c", "sbc_dec.c")]
    if not os.path.exists(lib) or any(os.path.getmtime(s) > os.path.getmtime(lib) for s in srcs):
        subprocess.check_call(["cc", "-std=c99", "-O2", "-shared", "-fPIC", "-o", lib] + srcs)
    sim = ctypes.CDLL(lib)
    sim.bt_sim_input.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    sim.bt_sim_output.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    sim.bt_sim_output.restype = ctypes.c_size_t
    sim.bt_sim_tick.argtypes = [ctypes.c_uint64]
    sim.bt_sim_pending.restype = ctypes.c_size_t
    sim.bt_sim_get_stats.argtypes = [ctypes.POINTER(SimStats)]
    sim.bt_sim_audio_read.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    sim.bt_sim_audio_read.restype = ctypes.c_size_t
    return sim


SIM = None
SIM_LOG = False
WAV_BT = None
_cb_keep = []


class BtEmu(czrun.Emu):
    def start(self):
        self.bt_powered = 0
        self.bt_t0 = time.monotonic()
        self.bt_pcm = bytearray()
        if not getattr(self.args, "net", False):
            czrun.F_ALL_HOST |= F_BT
        super().start()
        if not getattr(self.args, "net", False):
            for ring in (OFF_BT + 16, OFF_BT + 32):
                self.u32(ring + 8, RING)
            threading.Thread(target=self._bt_pump, daemon=True).start()

    def _bt_pump(self):
        buf = ctypes.create_string_buffer(RING)
        pcm = ctypes.create_string_buffer(4096 * 4)
        h2g, g2h = OFF_BT + 16, OFF_BT + 32
        while not self.stop:
            powered = self.u32(OFF_BT)
            if powered and not self.bt_powered:
                SIM.bt_sim_reset()
            self.bt_powered = powered
            if powered:
                head, tail = self.u32(g2h), self.u32(g2h + 4)
                n = (head - tail) & 0xFFFFFFFF
                if 0 < n <= RING:
                    start = tail % RING
                    first = min(n, RING - start)
                    data = bytes(self.mm[OFF_BT_G2H + start: OFF_BT_G2H + start + first])
                    if first < n:
                        data += bytes(self.mm[OFF_BT_G2H: OFF_BT_G2H + n - first])
                    SIM.bt_sim_input(data, len(data))
                    self.u32(g2h + 4, tail + n)
                SIM.bt_sim_tick(int((time.monotonic() - self.bt_t0) * 1000))
                head, tail = self.u32(h2g), self.u32(h2g + 4)
                space = RING - ((head - tail) & 0xFFFFFFFF)
                if space > 0 and SIM.bt_sim_pending():
                    got = SIM.bt_sim_output(buf, space)
                    data = buf.raw[:got]
                    start = head % RING
                    first = min(got, RING - start)
                    self.mm[OFF_BT_H2G + start: OFF_BT_H2G + start + first] = data[:first]
                    if first < got:
                        self.mm[OFF_BT_H2G: OFF_BT_H2G + got - first] = data[first:]
                    self.u32(h2g, head + got)
                if WAV_BT:
                    frames = SIM.bt_sim_audio_read(pcm, 4096)
                    if frames:
                        self.bt_pcm += pcm.raw[:frames * 4]
            time.sleep(0.002)

    def finish(self):
        if SIM is not None and not getattr(self.args, "net", False):
            st = SimStats()
            SIM.bt_sim_get_stats(ctypes.byref(st))
            print(f"\n[qemu_bt] sim: cmds {st.cmds} events {st.events} unknown {st.unknown_cmds} "
                  f"paired {st.paired_mask:#x} connected {st.connected_mask:#x} a2dp state {st.a2dp_state} "
                  f"packets {st.a2dp_packets} sbc frames {st.a2dp_frames} bad {st.a2dp_bad} "
                  f"rate {st.sbc_rate} ch {st.sbc_channels} bitpool {st.sbc_bitpool} pcm {st.pcm_frames}")
            if WAV_BT and self.bt_pcm:
                with wave.open(WAV_BT, "wb") as w:
                    w.setnchannels(st.sbc_channels or 2)
                    w.setsampwidth(2)
                    w.setframerate(st.sbc_rate or 44100)
                    w.writeframes(bytes(self.bt_pcm))
                print(f"[qemu_bt] bt audio: {len(self.bt_pcm)} bytes -> {WAV_BT}")
        super().finish()


def main():
    global SIM, SIM_LOG, WAV_BT
    argv = []
    it = iter(sys.argv[1:])
    for a in it:
        if a == "--sim-log":
            SIM_LOG = True
        elif a == "--wav-bt":
            WAV_BT = next(it)
        else:
            argv.append(a)
    SIM = build_sim()
    if SIM_LOG:
        cb = ctypes.CFUNCTYPE(None, ctypes.c_char_p)(lambda s: print("[sim] " + s.decode(), flush=True))
        _cb_keep.append(cb)
        SIM.bt_sim_set_logger(cb)
    czrun.Emu = BtEmu
    sys.argv = [sys.argv[0]] + argv
    return czrun.main()


if __name__ == "__main__":
    sys.exit(main())
