"""Infrared: the `ir` command and the Remote app (a learning remote control).  The other side, a
remote control in front of the receiver and what the LED sends, is tools/emu/czir.py."""
import re
import time

from czlib import test, check, Skip, image_stats, image_diff


def _ir(g):
    ir = getattr(g.emu, "ir", None)
    if ir is None:
        raise Skip("czrun has no simulated infrared (tools/emu/czir.py)")
    return ir


def _until(cond, secs):
    end = time.time() + secs
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.02)
    return False


def _press(g, ir, d):
    """A key press on the simulated remote control, once the guest listens."""
    check(_until(ir.listening, 4), "the guest does not listen")
    time.sleep(0.2)
    check(ir.send(d), "the guest stopped listening")


@test("ir_command", "ir")
def ir_command(ctx):
    """`ir recv` decodes NEC and shows raw durations, `ir send` sends known protocols with their
    repeats and the buttons of a file, `ir test` hears itself; the receiver is off afterwards."""
    ctx.require_symbols("cz_ir_send", what="IR driver")
    import czir
    with ctx.guest("ir-command", sd=ctx.sd_image("ir")) as g:
        ir = _ir(g)
        g.boot(15)
        check("receiver off" in g.cmd("ir"), "receiver on at boot")
        m = g.mark()
        g.serial("ir recv -r 3\n")
        _press(g, ir, czir.received(czir.nec(0x04, 0x08, 2)))
        check(g.wait(r"NEC  address 0x04  command 0x08", 4, start=m), f"not decoded: {g.since(m)!r}")
        check(g.wait(r"9060 4440 6[12]0", 2, start=m), f"no durations: {g.since(m)!r}")
        ir.send([100, 3000, 80])
        check(g.wait(r"noise \(3 edges\)", 4, start=m), "noise not reported")
        check(_until(lambda: not ir.listening(), 5), "the receiver stays on after `ir recv`")
        time.sleep(0.3)

        g.cmd("ir send NEC 0x04 0x08 3")
        check([len(d) for _, _, d in ir.sent] == [67, 3, 3], f"NEC frames: {[len(d) for _, _, d in ir.sent]}")
        check(ir.sent[0][0] == 38000 and ir.sent[0][2] == czir.nec(4, 8), "NEC durations")
        del ir.sent[:]
        g.cmd("ir send SIRC 1 0x15")
        check(len(ir.sent) == 3 and all(h == 40000 and len(d) == 25 for h, _, d in ir.sent), "SIRC: 3 frames at 40 kHz")
        del ir.sent[:]
        g.cmd("ir send RC5 0 12")
        g.cmd("ir send RC5 0 12")
        check(len(ir.sent) == 2 and ir.sent[0][2] != ir.sent[1][2], "RC5 toggle bit")

        ir.loop = True
        check("received the same" in g.cmd("ir test", expect="received"), "ir test with a reflection")
        ir.loop = False
        check("received nothing" in g.cmd("ir test", expect="received"), "ir test without one")

        for line in ("Filetype: IR signals file", "Version: 1", "#", "name: Lamp on", "type: raw", "frequency: 36000",
                     "duty_cycle: 0.500000", "data: 1000 500 500 500 500 1000 500"):
            g.cmd(f"echo '{line}' >> /sd/lamp.ir", quiet_s=0.2)
        check("Lamp on" in g.cmd("ir send /sd/lamp.ir"), "buttons of a file")
        del ir.sent[:]
        g.cmd("ir send /sd/lamp.ir 'lamp on'")
        check(ir.sent == [(36000, 50, [1000, 500, 500, 500, 500, 1000, 500])], f"raw: {ir.sent}")
        check("no button" in g.cmd("ir send /sd/lamp.ir off"), "missing button")
        check("ir:" in g.cmd("ir send /sd/none.ir x; echo status=$?"), "missing file")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return "NEC decoded; NEC with repeats, SIRC x3, RC5 toggle, a raw file button sent; reflection test"


@test("remote_app", "ir")
def remote_app(ctx):
    """Remote app: new remote, learn an NEC button (remote-learn.png, remote-received.png, T sends
    it), a long air conditioner code stays raw, Enter sends (held: repeats), rename and delete, the
    .ir file on the card, the list (remote-list.png), a broken file, HOME turns the receiver off."""
    ctx.require_symbols("cz_ir_send", what="IR driver")
    import czir
    with ctx.guest("remote-app", sd=ctx.sd_image("remote")) as g:
        ir = _ir(g)
        g.boot(15)
        g.wait_quiet(1.0, 6)
        g.serial("app remote\n")
        check(g.wait(r"ui: app remote started", 4), "remote app did not start")
        time.sleep(0.8)
        g.shot(ctx.artifact("remote-empty.png"))
        g.key("ENTER")
        time.sleep(0.5)
        g.key("ENTER")                        # learn from a remote control
        time.sleep(0.4)
        g.type("TV")
        g.key("ENTER")
        time.sleep(0.6)
        g.key("TAB")                          # the key pad -> the button list
        time.sleep(0.4)
        g.key("ENTER")                        # "+ Learn"
        time.sleep(0.5)
        g.type("Power")
        g.key("ENTER")
        check(_until(ir.listening, 4), "not listening")
        time.sleep(1.0)
        waiting = ctx.artifact("remote-learn.png")
        g.shot(waiting)
        ir.send([90, 2000, 100, 3000, 80, 500, 90])   # not a signal
        time.sleep(0.6)
        g.shot(ctx.artifact("remote-noise.png"))
        check(ir.listening(), "noise ended the learning")
        _press(g, ir, czir.received(czir.nec(0x04, 0x08, 1)))
        time.sleep(0.8)
        got = ctx.artifact("remote-received.png")
        g.shot(got)
        check(not ir.listening(), "the receiver stays on after the signal")
        g.key("t")
        time.sleep(0.5)
        check(len(ir.sent) == 1 and ir.sent[0][2] == czir.nec(4, 8), "T does not send the learned code cleanly")
        g.key("ENTER")
        time.sleep(1.0)

        # an air conditioner: two different AEHA frames in one message
        def aeha(bits):
            d = [3456, 1728]
            for i in range(bits):
                d += [432, 1296 if i % 3 == 0 else 432]
            return d + [432]
        ac = aeha(64) + [10000] + aeha(152)
        g.key("n")
        time.sleep(0.5)
        g.type("Cool 26")
        g.key("ENTER")
        _press(g, ir, ac)
        time.sleep(0.8)
        g.shot(ctx.artifact("remote-received-ac.png"))
        g.key("ENTER")
        time.sleep(1.0)
        for name, cmd in (("Volume up", 0x10), ("Volume down", 0x11), ("Input", 0x12), ("Channel list", 0x13)):
            g.key("n")
            time.sleep(0.4)
            g.type(name)
            g.key("ENTER")
            _press(g, ir, czir.received(czir.nec(0x04, cmd)))
            time.sleep(0.5)
            g.key("ENTER")
            time.sleep(0.5)
        time.sleep(2.0)                       # toast
        grid = ctx.artifact("remote-grid.png")
        g.shot(grid)
        text = g.cmd("cat /sd/remotes/TV.ir")
        check("Filetype: IR signals file" in text and "name: Power" in text and "protocol: NEC" in text and
              "command: 08 00 00 00" in text and "name: Cool 26" in text and "type: raw" in text, f"file: {text!r}")

        # selected: the last one; two to the left and up is "Cool 26"
        del ir.sent[:]
        g.key("ENTER")
        time.sleep(0.5)
        check([d for _, _, d in ir.sent] == [czir.nec(4, 0x13)], f"Enter sent {len(ir.sent)} frames")
        del ir.sent[:]
        KEY_ENTER = (2, 9)
        g.emu.push_event(1, 1, row=KEY_ENTER[0], col=KEY_ENTER[1])
        time.sleep(1.0)
        g.shot(ctx.artifact("remote-sending.png"))
        g.emu.push_event(1, 0, row=KEY_ENTER[0], col=KEY_ENTER[1])
        time.sleep(0.5)
        n = len(ir.sent)
        check(6 <= n <= 12 and all(len(d) == 3 for _, _, d in ir.sent[1:]), f"held for 1 s: {n} frames")
        time.sleep(0.5)
        check(len(ir.sent) == n, "it goes on sending after the release")
        for k in ("UP", "LEFT"):
            g.key(k)
            time.sleep(0.2)
        del ir.sent[:]
        g.key("ENTER")
        time.sleep(1.0)
        check([d for _, _, d in ir.sent] == [ac], "the air conditioner code changed")

        g.key("e")
        time.sleep(0.5)
        g.type("!")
        g.key("ENTER")
        time.sleep(0.5)
        g.key("LEFT")
        time.sleep(0.2)
        g.key("d")
        time.sleep(0.5)
        g.key("ENTER")
        time.sleep(0.6)
        text = g.cmd("cat /sd/remotes/TV.ir")
        check("name: Cool 26!" in text and "name: Power" not in text, f"rename / delete: {text[-300:]!r}")

        g.cmd("echo hello > /sd/remotes/Broken.ir")
        g.key("ESC")
        time.sleep(0.5)
        g.key("ESC")
        time.sleep(0.5)
        g.key("ESC")
        time.sleep(0.5)
        g.serial("app remote\n")
        time.sleep(1.0)
        lst = ctx.artifact("remote-list.png")
        g.shot(lst)
        g.key("DOWN")
        g.key("ENTER")
        time.sleep(0.6)
        g.shot(ctx.artifact("remote-broken.png"))
        g.key("ENTER")
        time.sleep(0.4)
        g.key("DOWN")
        g.key("ENTER")                        # TV
        time.sleep(0.5)
        g.key("TAB")
        time.sleep(0.4)
        g.key("r")
        check(_until(ir.listening, 4), "R does not learn again")
        g.key("HOME")
        check(_until(lambda: not ir.listening(), 3), "the receiver stays on after HOME")
        time.sleep(0.5)
        g.shot(ctx.artifact("remote-launcher.png"))
        check(not g.faulted(), f"fault: {g.faulted()}")
    check(image_diff(waiting, got) > 0.05, "the received signal is not shown")
    check(image_stats(grid)[1] > 0.1, "the grid is empty")
    return f"learned NEC and a two-frame AEHA code, held Enter: {n} frames, renamed, deleted, receiver off after HOME"


@test("remote_keypad", "ir")
def remote_keypad(ctx):
    """The key pad of a remote (remote-pad.png): one press sends, F/Z/X/C too, two quick keys both
    go out, held repeats, a modifier or an unsupported button sends nothing; a free key learns a
    button; K moves one to another key (swapping), the file keeps the keys; the pad while sending
    (remote-pad-sending.png) and the button list (remote-pad-edit.png)."""
    ctx.require_symbols("cz_ir_send", what="IR driver")
    import czir
    names = ["Power", "Input", "1", "2", "3", "Volume up", "Volume down", "\u51b7\u623f 26", "Mute", "Netflix",
             "Channel up", "Channel down", "Home", "Back"]
    keys = "4567890ERTYUIO"
    with ctx.guest("remote-keypad", sd=ctx.sd_image("remote-pad")) as g:
        ir = _ir(g)
        g.boot(15)
        g.wait_quiet(1.0, 6)
        g.cmd("mkdir -p /sd/remotes")
        g.cmd("echo 'Filetype: IR signals file' > /sd/remotes/TV.ir; echo 'Version: 1' >> /sd/remotes/TV.ir")
        for i, name in enumerate(names + ["Lamp", "Old"]):
            key = {"Lamp": "F", "Old": "Z"}.get(name)
            proto = "Pioneer" if name == "Old" else "NEC"
            for line in ([f"# key: {key}"] if key else []) + [f"name: {name}", "type: parsed", f"protocol: {proto}",
                         "address: 04 00 00 00", f"command: {i:02X} 00 00 00"]:
                g.cmd(f"echo '{line}' >> /sd/remotes/TV.ir", quiet_s=0.05)
        g.serial("app remote\n")
        check(g.wait(r"ui: app remote started", 4), "remote app did not start")
        time.sleep(0.8)
        g.key("DOWN")
        g.key("ENTER")
        time.sleep(0.6)
        pad = ctx.artifact("remote-pad.png")
        g.shot(pad)

        def sent():
            time.sleep(0.45)
            out = [d for _, _, d in ir.sent]
            del ir.sent[:]
            return out
        for i, k in enumerate(keys):
            g.key(k.lower())
            got = sent()
            check(got == [czir.nec(4, i)], f"key {k}: {len(got)} frames")
        MATRIX_F, MATRIX_E = (2, 3), (1, 2)       # through the real keymap: F is UP elsewhere
        for (row, col), cmd in ((MATRIX_F, 14), (MATRIX_E, 7)):
            g.emu.push_event(1, 1, row=row, col=col)
            time.sleep(0.04)
            g.emu.push_event(1, 0, row=row, col=col)
            check(sent() == [czir.nec(4, cmd)], f"matrix key {row},{col}")
        # the second key goes down before the first is up
        g.emu.push_event(1, 1, row=MATRIX_F[0], col=MATRIX_F[1])
        time.sleep(0.02)
        g.emu.push_event(1, 1, row=MATRIX_E[0], col=MATRIX_E[1])
        time.sleep(0.03)
        g.emu.push_event(1, 0, row=MATRIX_F[0], col=MATRIX_F[1])
        g.emu.push_event(1, 0, row=MATRIX_E[0], col=MATRIX_E[1])
        time.sleep(0.4)
        got = [d for d in sent() if len(d) > 3]
        check(got == [czir.nec(4, 14), czir.nec(4, 7)], f"two quick keys: {len(got)} frames")
        g.emu.push_event(1, 1, row=MATRIX_E[0], col=MATRIX_E[1])
        time.sleep(1.0)
        g.shot(ctx.artifact("remote-pad-sending.png"))
        g.emu.push_event(1, 0, row=MATRIX_E[0], col=MATRIX_E[1])
        held = sent()
        check(6 <= len(held) <= 12 and all(len(d) == 3 for d in held[1:]), f"held for 1 s: {len(held)} frames")
        g.key("e", "ctrl")
        g.key("q")
        g.key("1")
        check(sent() == [] and not ir.listening(), "Ctrl+E or a key outside the grid sends")
        g.key("z")
        time.sleep(0.4)
        check(sent() == [], "an unsupported button sends")
        g.key("ENTER")
        time.sleep(0.4)

        g.key("m")                                # free: learn
        time.sleep(0.5)
        g.type("Sleep")
        g.key("ENTER")
        _press(g, ir, czir.received(czir.nec(0x04, 0x55)))
        time.sleep(0.6)
        g.key("ENTER")
        time.sleep(2.2)
        del ir.sent[:]
        g.key("m")
        check(sent() == [czir.nec(4, 0x55)], "the learned key does not send")

        g.key("TAB")                              # selected: the last one sent, "Sleep"
        time.sleep(0.5)
        g.shot(ctx.artifact("remote-pad-edit.png"))
        g.key("k")
        time.sleep(0.4)
        g.shot(ctx.artifact("remote-pad-choose.png"))
        g.key("4")
        time.sleep(0.5)
        g.key("TAB")
        time.sleep(0.4)
        g.key("4")
        check(sent() == [czir.nec(4, 0x55)], "K does not move the button")
        g.key("m")
        check(sent() == [czir.nec(4, 0)], "the buttons do not swap their keys")
        text = g.cmd("cat /sd/remotes/TV.ir").replace("\r", "")
        check("# key: 4\nname: Sleep" in text and "# key: M\nname: Power" in text and "# key: 5\nname: Input" in text and
              "# key: F\nname: Lamp" in text, f"keys in the file: {text[:300]!r}")
        g.key("ESC")
        time.sleep(0.5)
        g.shot(ctx.artifact("remote-pad-list.png"))
        g.key("ENTER")                            # still selected
        time.sleep(0.6)
        g.key("m")
        check(sent() == [czir.nec(4, 0)], "the keys are lost after opening it again")
        check(not g.faulted(), f"fault: {g.faulted()}")
    check(image_stats(pad)[1] > 0.1, "the pad is empty")
    return "16 keys send with one press, rollover, held, a free key learns, K swaps, the file keeps the keys"


def _ac_bytes(d, ones_from=800):
    """The bits of an air conditioner's signal, least significant first; headers and gaps are left out."""
    bits = [int(d[i + 1] > ones_from) for i in range(0, len(d) - 1, 2) if d[i] < 1000 and d[i + 1] < 5000]
    return bytes(sum(b << k for k, b in enumerate(bits[i:i + 8])) for i in range(0, len(bits) // 8 * 8, 8))


@test("remote_ac", "ir")
def remote_ac(ctx):
    """Air conditioner presets: `ir ac`, then the app: New remote > Air conditioner > Mitsubishi Electric
    (remote-ac-brands.png), power, temperature, mode and fan (remote-ac.png): each change is sent as a
    whole state, quick keys as one; off sends nothing but off; the state is kept in the file."""
    ctx.require_symbols("cz_ir_ac_encode", what="IR driver")
    with ctx.guest("remote-ac", sd=ctx.sd_image("remote-ac")) as g:
        ir = _ir(g)
        g.boot(15)
        g.wait_quiet(1.0, 6)
        g.cmd("ir ac toshiba off cool 20 auto")
        check(len(ir.sent) == 1 and len(ir.sent[0][2]) == 2 * (2 * 72 + 4) - 1, f"ir ac: {ir.sent}")
        check("usage" in g.cmd("ir ac sharp on fan 20 auto"), "a mode that Sharp does not have")
        del ir.sent[:]

        def state():
            check(_until(lambda: ir.sent, 3), "nothing sent")
            time.sleep(0.6)
            check(len(ir.sent) == 1, f"{len(ir.sent)} signals instead of one")
            b = _ac_bytes(ir.sent.pop()[2])
            check(len(b) == 36 and b[:18] == b[18:] and b[17] == sum(b[:17]) & 255, f"bad code: {b.hex()}")
            return b[5], b[6], b[7] + 16, b[9]

        g.serial("app remote\n")
        check(g.wait(r"ui: app remote started", 4), "remote app did not start")
        time.sleep(0.8)
        g.key("ENTER")
        time.sleep(0.4)
        g.shot(ctx.artifact("remote-new.png"))
        g.key("DOWN")
        g.key("ENTER")
        time.sleep(0.4)
        g.shot(ctx.artifact("remote-ac-brands.png"))
        g.key("DOWN")
        g.key("ENTER")
        time.sleep(0.4)
        g.key("ENTER")                        # the brand is the name
        time.sleep(0.8)
        g.shot(ctx.artifact("remote-ac-off.png"))
        g.key("DOWN")                         # off: only the number changes
        time.sleep(0.8)
        check(not ir.sent, "a key sent while the air conditioner is off")
        g.key("ENTER")
        check(state() == (0x20, 0x18, 25, 0xC0), "on, cool, 25")
        for _ in range(3):
            g.key("UP")
        check(state() == (0x20, 0x18, 28, 0xC0), "three quick keys: 28 degrees")
        g.key("RIGHT")
        check(state()[1] == 0x08, "heat")
        g.key("w")
        check(state()[3] == 0x41, "fan low")
        g.shot(ctx.artifact("remote-ac.png"))
        g.key("s")
        check(state() == (0x20, 0x08, 28, 0x41), "S sends the same again")
        g.key("RIGHT")
        g.key("RIGHT")
        check(state()[1] == 0x38, "fan only")
        g.shot(ctx.artifact("remote-ac-fan.png"))
        g.key("ENTER")
        g.key("ESC")                          # at once: it is still sent
        check(state()[0] == 0, "off")
        g.shot(ctx.artifact("remote-ac-list.png"))
        text = g.cmd("cat '/sd/remotes/Mitsubishi Electric.ir'")
        check("# ac: mitsubishi off fan 28 low" in text, f"file: {text!r}")
        g.key("ENTER")
        time.sleep(0.6)
        g.key("ENTER")
        check(state()[:2] == (0x20, 0x38), "opened again")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return "Toshiba by command; Mitsubishi in the app: on, 3 keys as one, mode, fan, again, off, file"
