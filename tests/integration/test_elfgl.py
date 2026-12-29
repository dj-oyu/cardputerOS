"""The public GL API through libcz in a real, permission-gated ELF app."""
from pathlib import Path
import subprocess
import sys

from czlib import check, test

ROOT = Path(__file__).resolve().parents[2]


@test("elfgl", "elf")
def elfgl(ctx):
    """Check the loader, revocation and two independent GPU process lifetimes."""
    ctx.require_symbols("cz_elfapp_scan", what="ELF apps")
    app = ctx.artifact("elfgl.elf")
    build = subprocess.run([sys.executable, "tools/mkelfapp.py", "-B", ctx.build_dir,
                            "-o", app, "tests/integration/elf_gl.c"], cwd=ROOT,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    check(build.returncode == 0, "mkelfapp: " + build.stdout[-1000:])
    img = ctx.sd_image("elfgl", no_music=True, no_apps=True, extra=[(app, "apps/elfgl.elf")])
    with ctx.guest("elfgl", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1, 6)
        for permission, expected in [("none", "NO_CONTEXT stage=1"), ("gpu", "PASS stage=0"),
                                     ("none", "NO_CONTEXT stage=1"), ("gpu", "PASS stage=0")]:
            g.cmd("elf allow elfgl " + permission)
            start = g.mark()
            g.serial("app elfgl\n")
            check(g.wait("elf: elfgl ended", 15, start=start), "app did not exit: " + g.since(start)[-1000:])
            output = g.since(start)
            check("elfgl " + expected + " error=0" in output, f"{permission}: {output[-1000:]}")
            check(("elfgl stream CPU" in output) == (permission == "gpu"), output[-1000:])
            check(g.wait("ui: app launcher started", 5, start=start), "launcher did not return")
    return ("GPU denial and revocation, mapped VBO, explicit flush, GLsync, retained scissor, clear, invalidate, split framebuffer blit, "
            "SSBO, textured VBO, ivec and mat2 uniforms, pixel readback, layer overflow, indexed client reuse and fence twice")
