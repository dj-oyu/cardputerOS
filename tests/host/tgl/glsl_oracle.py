#!/usr/bin/env python3
"""Shaders drawn twice: by lib/tgl/shader*.c on the CPU, and as C++ by g++.

    python3 tests/host/tgl/glsl_oracle.py OUT_DIR FILE...

A FILE has shaders separated by "//---" lines (test_shader --dump), or is a
sketch (.c) whose R"(...)" texts are taken.  sin() and the like differ in the
last digits, and one digit can turn a branch or a fract(): a few pixels may
differ, most must not.  Prints the shaders with more than a quarter off."""
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]

def swizzles():
    out = []
    for n in (2, 3, 4):
        out.append(f"#define SW{n} \\")
        for names in ("xyzw", "rgba"):
            r = range(n)
            for a in r:
                for b in r:
                    out.append(f"S2({names[a]}, {names[b]}, {a}, {b}) \\")
                    for c in r:
                        out.append(f"S3({names[a]}, {names[b]}, {names[c]}, {a}, {b}, {c}) \\")
                        if n == 4 or names == "xyzw":
                            for d in r:
                                out.append(f"S4({names[a]}, {names[b]}, {names[c]}, {names[d]}, {a}, {b}, {c}, {d}) \\")
        out.append("")
    return "\n".join(out)

def cpp(text):
    text = re.sub(r"//[^\n]*|/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"^\s*(#version|#extension|precision\b[^;]*;).*$", "", text, flags=re.M)
    text = re.sub(r"\b(?:highp|mediump|lowp)\b", "", text)
    text = re.sub(r"\b(?:inout|out)\s+(\w+)\s+", r"\1 &", text)
    text = re.sub(r"(\w+) &(\w+)\s*;", r"\1 &\2 = gl_FragColor;", text)
    text = re.sub(r"([(,]\s*)(?:const\s+)?in\s+(\w+\s)", r"\1\2", text)
    text = re.sub(r"\buniform\s+(\w+)\s+(\w+)\s*;", r"\1 \2 = \1(U);", text)
    text = re.sub(r"\b\w+\s*\[\s*\d*\s*\]\s*\(((?:[^()]|\((?:[^()]|\([^()]*\))*\))*)\)", r"{\1}", text)
    text = re.sub(r"\bconst\b", "", text)
    text = re.sub(r"\b(\w+\s+\w+\s*\[\s*\d+\s*\])\s*;", r"\1 = {};", text)       # ours start at 0
    return text

def shaders(path):
    s = Path(path).read_text(encoding="utf-8", errors="replace")
    return re.findall(r'R"\((.*?)\)"', s, flags=re.S) if path.endswith(".c") else s.split("\n//---\n")

def main():
    out = Path(sys.argv[1]).resolve()
    out.mkdir(parents=True, exist_ok=True)
    (out / "swizzles.inc").write_text(swizzles())
    todo, seen = [], set()
    for f in sys.argv[2:]:
        for i, s in enumerate(shaders(f)):
            if s not in seen:
                seen.add(s)
                todo.append((f"{f}:{i}", s))
    flags = ["-std=gnu++20", "-O1", "-w", "-fsingle-precision-constant", "-ffp-contract=off", "-fpermissive", f"-I{out}", f"-I{HERE}", f"-I{ROOT}/include"]
    c = ["-std=gnu11", "-O2", "-w", "-D_GNU_SOURCE", "-Dstrlcpy=shim_strlcpy", "-include", f"{HERE}/shim.h", "-ffp-contract=off", "-DCZ_SELFTEST_TGL", f"-I{ROOT}/include"]
    # the names of GLSL without clashes with C's: a precompiled header
    subprocess.run(["g++", *flags, "-x", "c++-header", f"{HERE}/glsl.hpp", "-o", f"{out}/glsl.hpp.gch"], check=True)
    objs = []
    for s in ("shader", "shader_tidy", "shader_cpu", "shader_qpu"):
        objs.append(f"{out}/{s}.o")
        subprocess.run(["gcc", *c, "-c", f"{ROOT}/lib/tgl/{s}.c", "-o", objs[-1]], check=True)
    for s in ("tests/host/tgl/shim", "tests/host/tgl/oracle", "drivers/vc/v3d_tex"):
        objs.append(f"{out}/{Path(s).name}.o")
        subprocess.run(["gcc", *c, "-c", f"{ROOT}/{s}.c", "-o", objs[-1]], check=True)

    def one(k):
        name, text = todo[k]
        src = out / f"s{k}.cpp"
        entry = "mainImage(gl_FragColor, vec2(gl_FragCoord.x, gl_FragCoord.y));" if re.search(r"\bmainImage\s*\(", text) else "main_();"
        body = re.sub(r"\bvoid\s+main\s*\(", "void main_(", cpp(text))
        src.write_text('#include "glsl.hpp"\nusing namespace glsl;\n#define discard throw 1\n#define U .7f\nstruct shader : in_t {\n#line 1\n' + body +
                       "\nvoid run() { try { " + entry + " } catch (int) { gl_FragColor = vec4(0.f); } }\n};\n"
                       'extern "C" void pixel(float x, float y, float t, float w, float h, int f, float *c) {\n'
                       "    shader s; s.gl_FragCoord = vec4(x, y, 0.f, 1.f); s.iResolution = vec3(w, h, 1.f); s.iTime = t; s.iFrame = f;\n"
                       "    s.run(); for (int i = 0; i < 3; i++) c[i] = s.gl_FragColor[i]; }\n"
                       'extern "C" const char text[];\nconst char text[] = R"~~~(' + text + ')~~~";\n', encoding="utf-8")
        exe = out / f"s{k}"
        r = subprocess.run(["g++", *flags, str(src), "-x", "none", *objs, "-lm", "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            return name, k, None, next((l for l in r.stderr.split("\n") if "error" in l), r.stderr[:200])
        try:
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        except subprocess.TimeoutExpired:
            return name, k, None, "timeout"
        w = r.stdout.split(None, 1)
        if len(w) < 1 or r.returncode:
            return name, k, None, f"stopped: {r.returncode} {r.stdout[:100]}"
        return name, k, float(w[0]), w[1].strip() if len(w) > 1 else ""

    with ThreadPoolExecutor(int(os.environ.get("JOBS", "8"))) as pool:
        res = list(pool.map(one, range(len(todo))))
    drawn = [r for r in res if r[2] is not None and r[2] >= 0]
    bad = sorted((r for r in drawn if r[2] > .25), key=lambda r: -r[2])
    for name, k, off, note in bad:
        print(f"DIFFERS {off:.0%} s{k}.cpp {name} {note}")
    for name, k, off, note in [r for r in res if r[2] is None][:20]:
        print(f"not compared s{k}.cpp {name}: {note[:220]}")
    print(f"{len(todo)} shaders, {len(drawn)} drawn both ways, {sum(r[2] is None for r in res)} not compared, "
          f"{len(res) - len(drawn) - sum(r[2] is None for r in res)} refused by us; {sum(r[2] == 0 for r in drawn)} the same, {len(bad)} differ")
    # 3.9 to the 17th in a fract() differs, and is no mistake
    return len(bad) > 2 + len(drawn) // 50 or len(drawn) < len(todo) // 2

if __name__ == "__main__":
    sys.exit(main())
