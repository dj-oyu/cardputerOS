"""Offscreen WebGL C profile on the emulator."""
from czlib import test


@test("webgl", "shell")
def webgl(ctx):
    with ctx.guest("webgl") as g:
        g.boot(15)
        g.cmd("webgltest", expect="webgltest PASS stage=0 error=0")
        g.cmd("v3d gltest pipeline", expect=r"draw=1 .*compute=1 .*qpu=0")
        g.cmd("webgltest native", timeout=45, expect="native reference failed=0")
        g.cmd("webgltest cube", timeout=40,
              expect=(r"cube frames=50 changed=1 heap_delta=-?[0-9]+ dma_delta=(?:0|-[0-9]+) heap_check=0 "
                      r"retired_delta=-?[0-9]+ net_delta=(?:0|-[0-9]+) live_delta=(?:0|-[0-9]+) "
                      r"dma_live_delta=(?:0|-[0-9]+)\b"))
    return "linked stages, discard, texture, compute and context lifetime"
