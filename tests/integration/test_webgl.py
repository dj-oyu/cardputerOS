"""Offscreen WebGL C profile on the emulator."""
from czlib import test


@test("webgl", "shell")
def webgl(ctx):
    with ctx.guest("webgl") as g:
        g.boot(15)
        for case in ("es", "zs", "wide", "lines", "derivatives", "samplers", "uniforms", "float", "uint", "mrt", "formats", "storage", "c30", "budget", "passes", "texnative"):
            g.cmd(f"webgltest {case}", timeout=45, expect=f"webgltest {case} PASS stage=0")
        g.cmd("webgltest matrix", timeout=75, expect="webgltest matrix PASS")
        g.cmd("webgltest fast", timeout=65, expect="fast reference cases=16 failed=0")
        g.cmd("webgltest", expect="webgltest PASS stage=0 error=0")
        g.cmd("webgltest arrays", expect="webgltest arrays PASS stage=0 error=0")
        g.cmd("webgltest stride", timeout=60, expect=r"stride 152x110 frames=10 native=0 .*changed=1 heap=0")
        g.cmd("webgltest materials", expect="webgltest materials PASS stage=0 error=0")
        g.cmd("webgltest attachments", expect="webgltest attachments PASS stage=0 error=0")
        g.cmd("webgltest cube_map", expect="webgltest cube_map PASS stage=0 error=0")
        g.cmd("webgltest instances", expect="webgltest instances PASS stage=0 error=0")
        g.cmd("webgltest coverage", expect="webgltest coverage PASS stage=0 error=0")
        g.cmd("webgltest queries", expect="webgltest queries PASS stage=0 error=0")
        g.cmd("v3d gltest pipeline", expect=r"draw=1 .*compute=1 .*qpu=0")
        g.cmd("webgltest resize", expect="webgltest resize PASS stage=0")
        g.cmd("webgltest rgba", expect="webgltest rgba PASS stage=0")
        g.cmd("v3d waits", expect=r"v3d waits (?:no completed attempt|bin mode=)")
        g.cmd("webgltest native", timeout=45, expect="native reference failed=0")
        g.cmd("webgltest cube", timeout=40,
              expect=(r"cube frames=50 changed=1 heap_delta=-?[0-9]+ dma_delta=(?:0|-[0-9]+) heap_check=0 "
                      r"retired_delta=-?[0-9]+ net_delta=(?:0|-[0-9]+) live_delta=(?:0|-[0-9]+) "
                      r"dma_live_delta=(?:0|-[0-9]+)\b"))
    return "linked stages, uniform and varying arrays, sprites, eight samplers, FBO copy, cube maps, instancing, coverage, queries, resize, RGBA, discard, compute and context lifetime"
