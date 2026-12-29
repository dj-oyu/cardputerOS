"""Who gets the worker cores when a page, `Worker`s and the compiler want them at once (formal/side/Wait.lean has the rules,
boot.selftest the kernel's part)."""
import re
import time

from czlib import test, check
from test_web_loading import _Loading

# Two Workers come and go for argv[2] seconds.
CHURN = """import {Worker} from "node:worker_threads";
const end = Date.now() + process.argv[2] * 1000; let turns = 0;
const up = () => new Promise((ok, no) => {
  const w = new Worker('const p = require("node:worker_threads").parentPort; p.postMessage("up"); p.on("message", () => {});', {eval: true});
  w.on("message", () => ok(w)); w.on("error", no);
});
console.log("CHURN BEGINS");
while (Date.now() < end) {
  const both = await Promise.all([up(), up()]);
  await new Promise(ok => setTimeout(ok, 200));
  for (const w of both) await w.terminate();
  turns++;
  await new Promise(ok => setTimeout(ok, 300));
}
console.log("CHURN ENDED", turns);
process.exit(0);
"""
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
# One call into the engine after the other, each long and without a look at anything else.
NATIVE = """<title>Native</title><p>x<script>
const from = new Float64Array(1 << 20), a = new Float64Array(1 << 20);
for (let i = 0, x = 7; i < from.length; i++) from[i] = x = (x * 48271) % 2147483647;
for (let n = 1; ; n++) {
  a.set(from);
  const t = Date.now();
  a.sort();
  let good = true;
  for (let i = 1; i < a.length; i += 997) good = good && a[i - 1] <= a[i];
  console.log("native " + n + " " + (Date.now() - t) + " ms " + good);
}</script>"""
# Files that take long to parse, and are right only if all of each has arrived in the tree.
PARTS = 6
PIECES = 9000
PARSE = "<title>Parse</title><p>x" + "".join(f"<script src=part{i}.js></script>" for i in range(PARTS)) + \
    "<script>console.log('parsed ' + [" + ",".join(f"sum{i}(1)" for i in range(PARTS)) + "].join(' '));</script>"


def part(i):
    body = "".join(f"function f{i}_{k}(a, b) {{ if (a > {k}) return [a, b, {{k: {k}}}]; return a * {k} + b; }}\n" for k in range(PIECES))
    return body + f"function sum{i}(a) {{ let s = 0; for (const f of [{','.join(f'f{i}_{k}' for k in range(PIECES))}]) {{ const x = f(a, {i}); s += Array.isArray(x) ? x[2].k : x; }} return s; }}\n"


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
        text = {"/busy": BUSY, "/large": LARGE, "/native": NATIVE, "/parse": PARSE}.get(path)
        m = re.fullmatch(r"/part(\d)\.js", path)
        if text or m:
            h.reply((text or part(int(m.group(1)))).encode(), ctype="text/html" if text else "text/javascript")
        return bool(text or m)


class _Cores(_Loading):
    """A guest with the programs on its card.  What goes wrong is kept, so that one run tells everything."""
    def __init__(self, ctx, name):
        extra = []
        for file, text in {"two.mjs": TWO, "churn.mjs": CHURN, "fresh0.ts": FRESH % 0, "fresh1.ts": FRESH % 1}.items():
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


@test("native", "cores")
def cores_native(ctx):
    """A page inside one long call of the engine gives its core back in time, and without a core it leaves core 0 to the others."""
    with _Cores(ctx, "cores-native") as b:
        g = b.g
        b.do(lambda: g.serial(f"web '{b.base}/cores/native'\n"), r"script: native 1 ", 30)
        g.cmd("cores reset")
        at = g.mark()
        check(g.wait(r"script: native \d+[\s\S]*?script: native \d+", 30, start=at), "the page stands still")
        look = int(re.search(r"had a core for (\d+) us", g.cmd("cores")).group(1)) / 1000
        b.took.append(f"looks {look:.0f} ms apart")
        if look > 60:
            b.wrong.append(f"{look:.0f} ms on a core without a look at who waits")
        b.limit(1)
        at, slow = g.mark(), 0
        for n in range(20):
            t = time.time()
            g.serial(f"echo pong{n}\n")
            check(g.wait(rf"[\r\n]pong{n}\b", 10, start=at), "the shell does not answer")
            slow = max(slow, time.time() - t)
            time.sleep(0.1)
        b.took.append(f"the shell answers 20 times in {slow * 1000:.0f} ms")
        if slow > 0.25:
            b.wrong.append(f"without a core for the page the shell takes {slow * 1000:.0f} ms")
        said = re.findall(r"script: native \d+ (\d+) ms (\w+)", g.since(0))
        b.took.append(f"{len(said)} calls of {said[0][0]} ms and more")
        if any(good != "true" for _, good in said):
            b.wrong.append("a call went wrong")
        return b.result()


@test("parse", "cores")
def cores_parse(ctx):
    """Cores that parse a page's scripts are given back in the middle too, and the trees are whole nevertheless."""
    want = "parsed " + " ".join(str(sum(k if 1 > k else k + i for k in range(PIECES))) for i in range(PARTS))
    with _Cores(ctx, "cores-parse") as b:
        g = b.g
        g.cmd("cores reset")
        for name, turn in ("alone", 0), ("while Workers come and go", 1):
            if turn:
                b.limit(3)               # the Workers want both, again and again
                began = b.expect("Workers", "node /sd/churn.mjs 25 &", "CHURN BEGINS", "node: [^\r\n]*", 25)
            at, t = g.mark(), time.time()
            g.serial(f"web '{b.base}/cores/parse?{turn}'\n")
            m = g.wait(r"script: (parsed [^\r\n]*|[^\r\n]*[Ee]rror[^\r\n]*)", 60, start=at)
            b.took.append(f"{name} {time.time() - t:.1f} s")
            if not m or m.group(1) != want:
                b.wrong.append(f"{name}: {m.group(1) if m else 'nothing'!r}, not {want!r}")
            if not turn:
                blind = int(re.search(r"(\d+) us without any", g.cmd("cores")).group(1)) / 1000
                b.took.append(f"{blind:.0f} ms without a look")
                if blind > 60:
                    b.wrong.append(f"{blind:.0f} ms of parsing without a look at who waits")
        for wait in 0.4, 0.8, 1.2:       # leave it in the middle
            g.serial(f"web '{b.base}/cores/parse?left'\n")
            time.sleep(wait)
            g.serial("web web:start\n")
            time.sleep(0.5)
        time.sleep(2)
        if "webparse" in g.cmd("ps"):
            b.wrong.append("somebody still parses for a page that has gone")
        m = g.wait(r"CHURN ENDED (\d+)|Error[^\r\n]*", 30, start=began)
        if m and m.group(1):
            b.took.append(f"two Workers {m.group(1)} times")
        else:
            b.wrong.append(f"Workers: {m.group(0) if m else 'they do not end'}")
        stops = sum(int(n) for n in re.findall(r"a worker parsed[^\r\n]*, stopped (\d+) times", g.cmd("dmesg 400")))
        b.took.append(f"stopped {stops} times")
        if stops < 2:
            b.wrong.append("too few for a test")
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
