"""The same GL entry points must dispatch to the caller's bound context."""
from czlib import test


@test("glcompat", "shell")
def glcompat(ctx):
    with ctx.guest("glcompat") as g:
        g.boot(15)
        g.cmd("glcompat", expect="glcompat PASS recorder=2 vbo=2")
        g.cmd("webgltest", expect="webgltest PASS stage=0 error=0")
        g.cmd("glcompat", expect="glcompat PASS recorder=2 vbo=2")
    return "recorder and VBO bindings, both destruction orders and linked program"
