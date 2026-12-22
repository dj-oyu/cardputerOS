"""Stage Hono tiny from npm (--typed optional) or its upstream TS archive."""
from pathlib import Path
import hashlib, json, posixpath, re, shutil, sys, tarfile
vendor = Path(sys.argv[1])
out = Path(sys.argv[2])
source = vendor.is_file()
if (out/"zhono").exists():
    sys.exit("use a fresh fixture directory to avoid stale declaration files")
dist = (vendor/"dist").resolve()
seen = set()
def visit(p):
    p = p.resolve()
    if p in seen:
        return
    target = out/"zhono"/p.relative_to(dist)
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(p, target)
    seen.add(p)
    for path in re.findall(r'from "([.][^"]+\.js)"', p.read_text(encoding="utf8")):
        visit(p.parent/path)
if source:
    # https://codeload.github.com/honojs/hono/tar.gz/refs/tags/v4.12.15
    if hashlib.sha256(vendor.read_bytes()).hexdigest() != "5f8ba645ed86859822399ab26d1d7e76166df4533db24514c8228392581f2d95":
        sys.exit("unexpected Hono source archive")
    with tarfile.open(vendor) as archive:
        prefix = "hono-4.12.15/src/"
        names = set(archive.getnames())
        def stage(name):
            if name in seen:
                return
            assert name.startswith(prefix)
            seen.add(name)
            data = archive.extractfile(name).read()
            target = out/"zhono"/name[len(prefix):]
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            for rel in re.findall(r"""(?:from\s+|import\()['"]([.][^'"]+)['"]""", data.decode()):
                base = posixpath.normpath(posixpath.join(posixpath.dirname(name), rel))
                stage(next(p for p in (base+".ts", base+"/index.ts", base) if p in names))
        stage(prefix+"preset/tiny.ts")
        (out/"zhono/LICENSE").write_bytes(archive.extractfile("hono-4.12.15/LICENSE").read())
else:
    meta = json.loads((vendor/"package.json").read_text())
    assert (meta["name"], meta["version"]) == ("hono", "4.12.15")
    visit(dist/"preset/tiny.js")
    shutil.copyfile(vendor/"LICENSE", out/"zhono/LICENSE")
if not source and "--typed" in sys.argv:
    # Keep the npm declaration hierarchy, colocated with its JS counterparts.
    shutil.copytree(dist/"types", out/"zhono", dirs_exist_ok=True)
src = Path("tests/oxide/app.ts").read_text().replace("./h/", "./zhono/")
if source:
    src = src.replace("preset/tiny.js", "preset/tiny.ts")
src = """const factor = 6;
const rows = [1, 2];
const count = rows.length;
const n: number = 9;
const user = { id: n, count };
""" + src + '\napp.get("/edit",(c:any)=>new Reply(String(factor*c.env.n)));\n'
if source or "--typed" in sys.argv:
    src = src.replace("const app:any=new Hono();", """declare global {
  interface Request { url: string; method: string }
  interface Response { body: string }
}
const app = new Hono<{ Bindings: { n: number } }>();""")
    src = src.replace("(c:any)=>", "(c)=>").replace("(e:any)=>", "(e)=>")
    src = src.replace('return Number(app.fetch({url:"http://localhost"+path,method:"GET"},{n}).body)',
                      'const reply=app.fetch({url:"http://localhost"+path,method:"GET"},{n});\n'
                      '  if (!(reply instanceof Reply)) throw Error("async response");\n'
                      '  return Number(reply.body)')
(out/"XHono.ts").write_bytes(src.encode())
shutil.copyfile("tests/oxide/zcode-server.mjs",out/"zox.mjs")
print(len(seen), "TS files" if source else "JS files")
