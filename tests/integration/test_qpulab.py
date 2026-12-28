"""Standalone QPU jobs must stay off the emulator's mailbox."""
from czlib import test, check


@test("qpulab", "shell")
def qpulab(ctx):
    with ctx.guest("qpulab") as g:
        g.boot(15)
        names = g.cmd("qpulab list", expect="radius").splitlines()
        expected = ("vpmcopy tmucopy dual vadd dot4 det3 relu verlet invlen softsign "
                    "bezier sobel median sharpen gauss morph variance luma yuvred "
                    "fftpower fir9 biquad goertzel cubic haar autocorr deglitch "
                    "frustum project radius")
        for name in expected.split():
            check(name in names, f"missing {name}")
        for args in ("unknown", "vadd extra", "profile", "profile fake all", "profile core list"):
            g.cmd("qpulab " + args, expect="usage: qpulab")
        for args in ("vpmcopy", "tmucopy", "all", "profile core vadd", "profile raster all"):
            g.cmd("qpulab " + args, expect="QPU unavailable")
    return "30 jobs, syntax and no-device paths"
