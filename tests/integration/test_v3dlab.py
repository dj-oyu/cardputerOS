"""V3D Lab discovery and argument handling without a GPU."""
from czlib import test, check


@test("v3dlab", "shell")
def v3dlab(ctx):
    with ctx.guest("v3dlab") as g:
        g.boot(15)
        events = g.cmd("v3d events", expect="l2_misses")
        check("13 both qpu_idle_cycles" in events and "0 raster fep_no_tiles_prims" in events,
              "bad performance event catalogue")
        for args in ("profile", "profile fake rings", "profile core rings 0 0"):
            g.cmd("v3dlab " + args, expect="usage: v3dlab")
        g.cmd("v3dlab profile raster tiles 0 2", expect="V3D unavailable")
        listing = g.cmd("v3dlab list", expect="lens")
        for name in ("tiles", "strip", "ribbon", "torus", "subpixel", "julia"):
            check(name in listing, f"missing {name}")
        for args in ("unknown", "tiles 360", "depth -1", "rings 0 361", "fan 0 0"):
            g.cmd("v3dlab " + args, expect="usage: v3dlab")
        g.cmd("v3dlab rings 359 360", expect="V3D unavailable")
    return "catalogue, invalid ranges and no-GPU exit"
