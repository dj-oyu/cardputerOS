"""Two EL0 processes running the same interpreter from libcz."""
from pathlib import Path
import re
import subprocess
import sys

from czlib import ROOT, Skip, check, test


APP = r'''
#include <cz/elfapp.h>
#include <cz/kernel.h>
#include <cz/oxide.h>
#include <cz/ui.h>

#define EVAL(js) cz_oxide_eval(js, sizeof(js) - 1, &out)
#define ASSERT_OK(test) do { if (!(test)) { \
    cz_printk(APP_ID " failed line=%d out=%d\n", __LINE__, out); return; \
} } while (0)

static void run(void *arg)
{
    (void)arg;
    int out = -1;
    ASSERT_OK(EVAL("globalThis.state = {values:[1,2,3], n:" SEED "};"
                   "state.values.map(v=>v*2).reduce((a,b)=>a+b,0);") == 0 && out == 12);
    ASSERT_OK(EVAL("state.n += state.values[2];") == 0 && out == EXPECT);
    cz_printk(APP_ID " ready value=%d\n", out);
    if (HOLD) {
        cz_ui_event_t e;
        while (cz_ui_get_event(&e, -1) != CZ_UI_EV_QUIT) {}
    } else {
        ASSERT_OK(EVAL("for (;;) {}") == -CZ_ETIMEDOUT && out == EXPECT);
        ASSERT_OK(EVAL("typeof state === 'undefined' ? 1 : 0;") == 0 && out == 1);
        ASSERT_OK(EVAL("const ;") == -CZ_EINVAL && out == 1);
        ASSERT_OK(EVAL("throw new Error('test');") == -CZ_EINVAL && out == 1);
        ASSERT_OK(EVAL("1.25;") == -CZ_EINVAL && out == 1);
        ASSERT_OK(EVAL("globalThis.state = {n:" SEED "+3};state.n;") == 0);
    }
    ASSERT_OK(EVAL("state.n;") == 0 && out == EXPECT);
    ASSERT_OK(cz_oxide_eval_reset() == 0);
    ASSERT_OK(EVAL("typeof state === 'undefined' ? 1 : 0;") == 0 && out == 1);
    ASSERT_OK(cz_oxide_eval_reset() == 0);
    cz_printk(APP_ID " isolated PASS\n");
}
CZ_ELF_APP(APP_ID, .title = APP_ID, .main = run);
'''


@test("oxide_el0", "elf")
def oxide_el0(ctx):
    """HDMI keeps the first app alive while the second runs and times out."""
    exports = Path(ctx.build_dir) / "exports.txt"
    if not exports.is_file() or "cz_oxide_eval" not in exports.read_text().split():
        raise Skip("build with --oxide-el0")
    check("cz_oxide_eval_reset" in exports.read_text().split(), "missing EL0 global reset")
    files = []
    for name, seed, hold in [("jsleft", 20, 1), ("jsright", 39, 0)]:
        source = Path(ctx.artifact(name + ".c"))
        elf = ctx.artifact(name + ".elf")
        source.write_text(f'#define APP_ID "{name}"\n#define SEED "{seed}"\n'
                          f'#define EXPECT {seed + 3}\n#define HOLD {hold}\n' + APP)
        result = subprocess.run([sys.executable, "tools/mkelfapp.py", "-B", ctx.build_dir,
                                 "-o", elf, source], cwd=ROOT, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        check(result.returncode == 0, result.stdout[-1000:])
        files.append((elf, "apps/" + name + ".elf"))
    img = ctx.sd_image("oxide-el0", no_music=True, no_apps=True, extra=files)
    with ctx.guest("oxide-el0", sd=img, extra={"hdmi": "1280x720"}) as g:
        g.boot(20)
        g.wait_quiet(1, 6)
        mark = g.mark()

        def expect(pattern):
            check(g.wait(pattern, 20, start=mark), f"{pattern}: {g.since(mark)[-1200:]}")

        g.serial("app jsleft\n")
        expect("jsleft ready value=23")
        g.serial("app jsright\n")
        expect("jsright ready value=42")
        mappings = re.findall(r"js(?:left|right) libcz at 0x[0-9a-fA-F]+ shared=(\d+) private=(\d+)",
                              g.since(mark))
        check(len(mappings) == 2 and mappings[0] == mappings[1] and all(map(int, mappings[0])),
              f"expected shared code and private data for both runtimes: {mappings}")
        expect("jsright isolated PASS")
        expect("elf: jsright ended")
        check("jsleft isolated PASS" not in g.since(mark), "left did not remain resident")
        g.serial("app quit jsleft\n")
        expect("jsleft isolated PASS")
        expect("elf: jsleft ended")
    return (f"two resident EL0 heaps, libcz shared={mappings[0][0]} private={mappings[0][1]}, "
            "retained globals, timeout, errors and reset")
