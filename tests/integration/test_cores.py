"""Who gets the worker cores when a page, `Worker`s and the compiler want them at once (formal/side/Wait.lean has the rules,
boot.selftest the kernel's part)."""
import re
import time

from czlib import test, check
from test_web_loading import _Loading

# Computes for ever, and says so now and then (the log takes 60 messages of a page).
BUSY = """<title>Busy</title><p>x<script>
for (let n = 1, s = 0; ; n++) {
  const t = Date.now();
  while (Date.now() - t < 1200) for (let i = 0; i < 2000; i++) s = (s * 31 + i) % 1000003;
  console.log("busy " + n);
}</script>"""

# Two Workers that say hello, then sit there; the program ends argv[2] seconds after it began.
TWO = """import {Worker} from "node:worker_threads";
const tag = process.argv[3], list = []; let n = 0;
console.log(tag, "ASKED");
for (let i = 0; i < 2; i++) {
  try {
    const w = new Worker('const p = require("node:worker_threads").parentPort; p.postMessage("up"); p.on("message", () => {});', {eval: true});
    w.on("message", () => { if (++n === 2) console.log(tag, "BOTH"); });
    w.on("error", e => console.log(tag, "ERROR", e.message));
    list.push(w);
  } catch (e) { console.log(tag, "ERROR", e.message); }
}
setTimeout(async () => { for (const w of list) await w.terminate(); console.log(tag, "ENDED", n); process.exit(0); }, process.argv[2] * 1000);
"""
# Has 72 MB in many pieces and one, and keeps them.
LARGE = """<title>Large</title><p>x<script>
const keep = [];
for (let i = 0; i < 40; i++) keep.push(new Uint8Array(1 << 20).fill(i));
keep.push(new Uint8Array(32 << 20).fill(1));
console.log("large " + keep.length);
</script>"""
FRESH = "const n: number = 40; interface A { a: number }\nconst x: A = {a: n + 2};\nconsole.log('FRESH%d', x.a);\n"


class _Pages:
    def answer(self, h, path, query, body):
        text = {"/busy": BUSY, "/large": LARGE}.get(path)
        if text:
            h.reply(text.encode(), ctype="text/html")
        return bool(text)


class _Cores(_Loading):
    """A guest with the programs on its card.  What goes wrong is kept, so that one run tells everything."""
    def __init__(self, ctx, name):
        extra = []
        for file, text in {"two.mjs": TWO, "fresh0.ts": FRESH % 0, "fresh1.ts": FRESH % 1}.items():
            path = ctx.artifact(f"{name}-{file}")
            with open(path, "w", newline="\n") as f:
                f.write(text)
            extra.append((path, file))
        super().__init__(ctx, name, sd=ctx.sd_image(name, no_music=True, no_apps=True, extra=extra, settings=["web.script_seconds=60", "web.script_mb=128"]))
        self.srv.hooks["cores"] = _Pages()
        self.wrong, self.took = [], []

    def busy_page(self):
        self.do(lambda: self.g.serial(f"web '{self.base}/cores/busy'\n"), r"script: busy 2", 20)

    def expect(self, what, line, rx, bad, timeout):
        """The line's answer: rx in time, and nothing like bad."""
        at, t = self.g.mark(), time.time()
        self.g.serial(line + "\n")
        m = self.g.wait(f"(?:{rx})|(?:{bad})", timeout, start=at)
        if m and re.fullmatch(rx, m.group(0)):
            self.took.append(f"{what} {time.time() - t:.1f} s")
        else:
            self.wrong.append(f"{what}: {m.group(0) if m else 'nothing in time'!r}")
        return at

    def compile(self, what, i):
        """fresh<i>.ts was never compiled before."""
        self.expect(what, f"node /sd/fresh{i}.ts", rf"FRESH{i} 42", r"node: [^\r\n]*|[Ee]rror[^\r\n]*", 25)

    def page_goes_on(self, what):
        if not self.g.wait(r"script: busy \d+[\s\S]*?script: busy \d+", 10, start=self.g.mark()):
            self.wrong.append(f"{what}: the page stands still")

    def limit(self, cores):
        """What the power manager allows; 1: computations have no worker at all."""
        self.g.cmd(f"cfg set power.cores {cores}")
        self.g.cmd("power policy powersave")
        if cores > 1:
            self.g.cmd("power policy ondemand")
        said = self.g.cmd("cores")
        check(f"limit {cores} of 4" in said, f"the limit is not set: {said}")

    def result(self):
        check(not self.g.faulted(), f"fault: {self.g.faulted()}")
        check(not self.wrong, "; ".join(self.wrong))
        return ", ".join(self.took)


@test("compile", "cores")
def cores_compile(ctx):
    """The page has a core and two Workers the others: a compile gets the page's, and the page goes on."""
    with _Cores(ctx, "cores-compile") as b:
        b.compile("a compile alone", 0)
        check(not b.wrong, f"no compiler here: {b.wrong}")
        b.busy_page()
        b.expect("two Workers", "node /sd/two.mjs 30 A &", "A BOTH", "A ERROR[^\r\n]*", 20)
        b.compile("a compile beside a page and two Workers", 1)
        b.page_goes_on("after the compile")
        return b.result()


@test("workers", "cores")
def cores_workers(ctx):
    """One worker less: two Workers get both, the page's too, and the page goes on."""
    with _Cores(ctx, "cores-workers") as b:
        b.busy_page()
        b.limit(3)
        b.expect("two Workers for two cores", "node /sd/two.mjs 15 B &", "B BOTH", "B ERROR[^\r\n]*", 20)
        b.page_goes_on("without a core")
        return b.result()


@test("none", "cores")
def cores_none(ctx):
    """The power manager allows no worker: a compile has one all the same; Workers wait, and begin when there is one again."""
    with _Cores(ctx, "cores-none") as b:
        b.limit(1)
        b.compile("a compile with no core allowed", 0)
        b.busy_page()
        at = b.expect("Workers with no core allowed", "node /sd/two.mjs 40 C &", "C ASKED", r"C ERROR[^\r\n]*|node: [^\r\n]*", 25)
        time.sleep(2)
        early = re.search(r"C (BOTH|ERROR[^\r\n]*)", b.g.since(at))
        b.page_goes_on("with no core allowed")
        b.limit(4)
        if early:
            b.wrong.append(f"Workers did not wait for a core: {early.group(0)}")
        elif not b.g.wait("C BOTH", 10, start=at):
            b.wrong.append("Workers do not begin when there is a core again")
        return b.result()


@test("memory", "cores")
def cores_memory(ctx):
    """The compiler has its fixed place in memory also while a page holds much of it, and after the page."""
    with _Cores(ctx, "cores-memory") as b:
        b.do(lambda: b.g.serial(f"web '{b.base}/cores/large'\n"), r"script: large 41", 30)
        used = int(re.search(r"heap: +\d+ +(\d+)", b.g.cmd("free")).group(1))
        check(used > 70 << 10, f"the page has only {used} KB")
        b.compile(f"a compile beside {used >> 10} MB", 0)
        b.g.cmd("app home")
        b.compile("a compile after it", 1)
        return b.result()
