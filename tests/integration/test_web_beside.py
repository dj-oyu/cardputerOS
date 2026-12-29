"""The scripts of a page on a core of their own (lib/web/beside.c); formal/side and tests/host/side have the queue."""
import re
import time

from czlib import test, check
from test_web_loading import _Loading

# Long work with changes in between, each change looked for afterwards; memory that has to grow; what only core 0 can do.
WORK = """<title>Work</title><p id=a>x<script>
const a = document.getElementById("a"); let s = 0, bad = 0;
for (let r = 0; r < 60; r++) {
  for (let i = 0; i < 40000; i++) s = (s * 31 + i) % 1000003;
  for (let k = 0; k < 90; k++) a.setAttribute("n" + k % 7, r + "-" + k + "x".repeat(k * 3));
  a.className = "c" + r;
  if (document.querySelector(".c" + r + '[n6^="' + r + '-83x"]') !== a) bad++;
}
let big = []; for (let i = 0; i < 200000; i++) big.push({i, t: "t" + i});
s += big.reduce((n, e) => n + e.i % 7, 0); big = null;
const v = crypto.getRandomValues(new Uint8Array(3000));
crypto.subtle.digest("SHA-256", new TextEncoder().encode("abc")).then(d => {
  console.log("work", s, bad, v.some(x => x), new Uint8Array(d)[0], new Date(0).getHours() >= 0);
  setTimeout(() => console.log("work done"), 30);
});
</script>"""
CHATTY = """<title>Chatty</title><p id=a>x<script>
const a = document.getElementById("a"); let n = 0;
for (let i = 0; i < 3000; i++) n += document.querySelectorAll("p").length;
console.log("chatty", n);
</script>"""
SPIN = "<title>Spin</title><p>x<script>console.log('spinning'); let a = document.querySelector('p'); for (;;) a.className = 'x';</script>"
REST = "<title>Rest</title><p>x"


class _Pages:
    """An area of the server (tests/host/web/spec.py)."""
    PAGES = {"/work": WORK, "/chatty": CHATTY, "/spin": SPIN, "/rest": REST}

    def answer(self, h, path, query, body):
        if path in self.PAGES:
            h.reply(self.PAGES[path].encode(), ctype="text/html")
        return path in self.PAGES


@test("beside", "web")
def web_beside(ctx):
    """The same page with web.script_core = 1 and 0: the same results; work goes to a worker core, chatter stays; leaving in
    the middle of a loop that only posts; the memory comes back."""
    out, ran, heap = [], [], []
    with _Loading(ctx, "web-beside", sd=ctx.sd_image("web-beside", no_music=True, settings=["web.script_seconds=30"])) as b:
        g = b.g
        b.srv.hooks["beside"] = _Pages()
        for core in (1, 0, 1):
            g.cmd(f"cfg set web.script_core {core}")
            at = g.mark()
            b.open("/beside/work", r"script: work done", 60)
            b.open("/beside/chatty", r"script: chatty \d+", 30)
            b.open("/beside/rest")
            log = g.since(at)
            out.append(re.findall(r"script: ((?:work|chatty) [^\r\n]*)", log))
            ran.append([tuple(map(int, m)) for m in re.findall(r"scripts ran (\d+) times on a core of their own, (\d+) times on core 0", log)])
            check(set(re.findall(r"scripts used \d+ KB at most, (\d+) KB left", log)) == {"0"}, f"memory is left: {log[-900:]}")
            heap.append(int(re.search(r"heap:\s+\d+\s+(\d+)", g.cmd("free")).group(1)))
        check(re.fullmatch(r"work \d+ 0 true 186 true", out[0][0]), f"{out[0]}")
        check(out[0] == out[1] == out[2] and len(out[0]) == 3, f"{out}")
        check(all(len(r) == 2 for r in ran), f"{ran}")
        check(ran[0][0][0] >= 20 and ran[2][0][0] >= 20, f"the work did not go to a core of its own: {ran}")
        check(ran[0][1][0] < 200, f"3000 questions, and it went to and fro: {ran}")
        check(all(w == 0 for w, _ in ran[1]), f"it did, against the setting: {ran}")
        b.do(lambda: g.serial(f"web '{b.base}/beside/spin'\n"), r"script: spinning", 20)
        t = time.time()
        b.open("/beside/rest")
        check(time.time() - t < 6, "leaving takes long")
        heap.append(int(re.search(r"heap:\s+\d+\s+(\d+)", g.cmd("free")).group(1)))
        check(max(heap[1:]) < heap[0] + 1024, f"heap grows: {heap} KB")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return f"work {ran[0][0]}, chatter {ran[0][1]}; heap {heap} KB"
