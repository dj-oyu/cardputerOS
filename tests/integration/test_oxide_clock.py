"""The clock of scripts run by `node` (lib/oxide/shell.rs)."""
import re

from czlib import test, check, Skip
from test_shell import shell_session

# Waits for 40 changes of Date.now() and prints: the median step, the time that performance.now() saw, the time that
# Date.now() saw, and whether all were whole numbers that never went back.
STEPS = ("const s=[];let a=Date.now(),b=a,p=performance.now(),good=Number.isInteger(a);"
         "while(s.length<40&&performance.now()-p<3000){const n=Date.now();"
         "if(n!==b){s.push(n-b);good=good&&n>b&&Number.isInteger(n);b=n}}"
         "p=performance.now()-p;s.sort((x,y)=>x-y);console.log('CLOCK',s[s.length>>1],Math.round(p),b-a,good)")


@test("clock", "oxide")
def oxide_clock(ctx):
    """Date.now() counts milliseconds, along with performance.now()."""
    if not ctx.info.has_cmd("node"):
        raise Skip("build with --oxide")
    g = shell_session(ctx, "oxide_clock", sd=ctx.sd_image("oxide_clock"))
    try:
        out = g.cmd(f'node -e "{STEPS}"', timeout=20, expect=r"CLOCK [^\r\n]*\d (true|false)")
        step, real, wall, good = re.findall(r"CLOCK (\S+) (\d+) (\d+) (true|false)", out)[-1]
        check(good == "true", f"not whole numbers that grow: {out[-200:]}")
        check(0 < float(step) <= 50, f"Date.now() goes in steps of {step} ms")
        check(abs(int(wall) - int(real)) <= 50, f"{wall} ms by Date.now(), {real} ms by performance.now()")
        return f"steps of {step} ms, {wall} ms in {real} ms"
    finally:
        g.stop()
