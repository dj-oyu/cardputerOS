"""TinyGL sketches: the `tgl` command and the editor's check, run and completion.

QEMU has no V3D, so the picture is the wireframe of the same triangles."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "tinygl-shots"
shots.mkdir(parents=True, exist_ok=True)

BROKEN = """// The error is on line 6.
int table[4];
void draw(float t)
{
    glClear(GL_COLOR_BUFFER_BIT);
    table[tglFrame() + 2] = 1;
}
"""
# Keys reach a GLUT program, F Z X C as letters too; it draws only after glutPostRedisplay(); q ends it.
GLUT = """#include <GL/glut.h>
#include <stdio.h>
#include <stdlib.h>
static float turn;
static void display(void)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    gluLookAt(0, 2, 5, 0, 0, 0, 0, 1, 0);
    glRotatef(turn, 0, 1, 0);
    glColor3f(1, 0.6, 0.1);
    glutSolidTeapot(1);
    glutSwapBuffers();
    printf("drawn at %d\\n", (int)turn);
}
static void reshape(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45, (double)w / h, 1, 20);
    glMatrixMode(GL_MODELVIEW);
}
static void keyboard(unsigned char key, int x, int y)
{
    if (key == 'q') exit(0);
    if (key == 'x') turn += 30;
    if (key == ' ') turn += 5;
    glutPostRedisplay();
}
static void special(int key, int x, int y) { if (key == GLUT_KEY_LEFT) turn -= 100; glutPostRedisplay(); }
int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutCreateWindow("keys");
    glEnable(GL_DEPTH_TEST);
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutKeyboardFunc(keyboard);
    glutSpecialFunc(special);
    glutMainLoop();
    return 0;
}
"""
SPIN = "void draw(float t) {\n  while (1) ;\n}\n"
# The deepest source the compiler allows must fit the 64 KiB stacks.
DEEP = ["float x; void draw(float t) { x = " + "(" * n + "t" + ")" * n + "; }\n" for n in (30, 5000)]
# A fragment shader's compiler has a thread of its own: as deep as it goes, and too deep.
def shader(body):
    return 'void draw(float t) {\n  tglShader(tglFragmentShader(R"(void main() { float x = iTime;\n' + body + '\ngl_FragColor = vec4(x); })"), 0, 0);\n}\n'


SHADERS = {"sh0.c": shader("x = " + "(" * 12 + "x" + ")" * 12 + ";"), "sh1.c": shader("x = " + "sin(" * 3000 + "x" + ")" * 3000 + ";"),
           "sh2.c": shader("{ if (x > 0.) " * 2000 + "x = 1.;" + "}" * 2000), "sh3.c": shader("y = 1.;")}
BLOCKS = "void draw(float t) " + "{ if (t > -1) " * 45 + "{ ; }" + "}" * 45 + "\n"

with tempfile.TemporaryDirectory(dir=build) as tmp:
    tmp = Path(tmp)
    card = tmp / "test.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card], check=True, stdout=subprocess.DEVNULL)

    def fat(tool, *args, image=card):
        return subprocess.check_output([tool, "-i", f"{image}@@1048576", *args])

    fat("mmd", "::gl")
    for name, text in {"glut.c": GLUT, "broken.c": BROKEN, "spin.c": SPIN, "deep0.c": DEEP[0], "deep1.c": DEEP[1],
                       "blocks.c": BLOCKS, **SHADERS, "typo.c": SPIN.replace("while (1) ;", "glVertx3f(0, 0, 0);")}.items():
        (tmp / name).write_text(text, newline="\n")
        fat("mcopy", tmp / name, "::gl/" + name)
    for name in ("cube.c", "waves.c", "v3dbench.c", "shader.c"):
        fat("mcopy", Path("examples/tinygl") / name, "::gl/" + name)

    def run(name, steps, check):
        own = tmp / f"{name}.img"
        shutil.copy(card, own)
        r = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img", "--sd", own,
                            "--timeout", "60", "--run", "; ".join(steps).replace("@", str(shots) + "/")],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        (shots / f"{name}.log").write_text(r.stdout)
        assert r.returncode == 0, r.stdout[-3000:]
        assert "PANIC" not in r.stdout, r.stdout[-3000:]
        check(r.stdout, own)

    # 1. the shell: JSON for scripts and agents
    shell = ["wait boot complete", "sleep 1"] + [f"serial tgl {c}\\n; sleep 0.8" for c in (
        "run /sd/gl/cube.c --frames 5 --shot /sd/cube.png", "run /sd/gl/broken.c --frames 5", "check /sd/gl/typo.c",
        "run /sd/gl/spin.c", "check /sd/gl/deep0.c", "check /sd/gl/deep1.c", "run /sd/gl/blocks.c --frames 1",
        "api glRot", "run /sd/gl/none.c")]

    def check_shell(log, image):
        reports = [json.loads(m) for m in re.findall(r'^\{"ok":.*\}', log, re.M)]
        assert len(reports) == 4, (len(reports), log[-3000:])
        cube, broken, spin, blocks = reports
        assert cube["ok"] and cube["frames"] == 5 and cube["triangles"] == 12 and cube["pixels"] > 300, cube
        assert cube["renderer"] == "wireframe" and cube["qpu_percent"] is None, cube
        assert broken["error"]["line"] == 6 and "outside the array" in broken["error"]["message"], broken
        assert spin["error"]["line"] == 2 and "too long" in spin["error"]["message"], spin
        assert blocks["ok"], blocks
        assert "typo.c:2:3: error: unknown function 'glVertx3f'" in log
        assert "deep0.c: ok," in log and re.search(r"deep1.c:1:\d+: error: nested too deep", log), log
        assert "void glRotatef(float degrees" in log and "none.c: No such file" in log, log[-800:]
        png = fat("mtype", "::cube.png", image=image)
        (shots / "tgl-shot.png").write_bytes(png)
        at, body = 8, b""
        while at < len(png):
            n, kind = struct.unpack(">I4s", png[at:at + 8])
            assert zlib.crc32(png[at + 4:at + 8 + n]) == struct.unpack(">I", png[at + 8 + n:at + 12 + n])[0], kind
            body += png[at + 8:at + 8 + n] if kind == b"IDAT" else b""
            at += n + 12
        assert len(zlib.decompress(body)) == 170 * (1 + 320 * 3)

    # 2. the editor
    editor = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 1",
        "key o+ctrl; sleep 0.5; key g; key ENTER; sleep 0.5; shot @picker.png; key c; key ENTER; sleep 0.6; shot @source.png",
        "key F5; wait running /sd/gl/cube.c; sleep 2; shot @run.png; key TAB; sleep 0.3; shot @line.png",
        "key TAB; sleep 0.3; shot @clean.png; key TAB; key SPACE; sleep 0.4; shot @paused.png; key N; sleep 0.3; key SPACE",
        "sleep 0.5; key ESC; sleep 0.4; shot @back.png",
        # a run time error comes back to its line
        "key o+ctrl; sleep 0.4; key g; key ENTER; sleep 0.4; key b; key b; key ENTER; sleep 0.5; key F5; sleep 1; shot @trap.png",
        "key UP; key END; key ENTER; sleep 0.3; type gLrO; key SPACE+ctrl; sleep 0.4; shot @complete.png",
        "type 9; sleep 0.2; key ENTER+ctrl; sleep 0.4; shot @syntax.png",
        "key z+ctrl; key z+ctrl; key z+ctrl; key z+ctrl; key z+ctrl; sleep 0.3; key SPACE+ctrl; sleep 0.4; shot @list.png; key ESC",
        "sleep 0.3; shot @undone.png",
        # HOME out of the preview keeps the draft
        "key F5; sleep 1; key s+ctrl; sleep 0.6",
        "key n+ctrl; sleep 0.3; key s+ctrl; sleep 0.3; type gl/new.c; key ENTER; sleep 0.7; key F5; sleep 0.4; shot @kind.png; key ENTER; sleep 0.4; shot @starter.png",
        "key F5; sleep 1.5; shot @starter-run.png; key ESC+fn; sleep 0.7; shot @home.png",
        r"serial app zcode\n; sleep 1; shot @restored.png; key ENTER+ctrl; sleep 0.4; shot @checked.png",
        "key s+ctrl; sleep 0.8", r"serial tgl run /sd/gl/new.c --frames 2\n; sleep 1; serial tgl run /sd/gl/new.c --frames 2 --vm\n; sleep 1",
        # the V3D benchmark's code: all seven scenes
        "key o+ctrl; sleep 0.4; key g; key ENTER; sleep 0.4; key v; key ENTER; sleep 0.7; key F5; wait running /sd/gl/v3dbench.c; sleep 0.8",
        "; ".join(f"shot @bench{i}.png; key RIGHT; sleep 0.8" for i in range(1, 8)) + "; key ESC; sleep 0.5; shot @bench-back.png",
    ]

    shaders = ["wait boot complete", "sleep 0.5", r"serial tgl run /sd/gl/shader.c --frames 2 --shot /sd/shader.png\n; sleep 3"] + [
        f"serial tgl run /sd/gl/sh{i}.c --frames 1\\n; sleep 1.5" for i in range(4)]

    def check_shaders(log, image):
        reports = [json.loads(m) for m in re.findall(r'^\{"ok":.*\}', log, re.M)]
        assert len(reports) == 5, (len(reports), log[-3000:])
        demo, fine, deep, blocks, typo = reports
        assert demo["ok"] and demo["pixels"] > 20000 and fine["ok"], (demo, fine)
        for bad in (deep, blocks):
            assert re.search(r"shader( line [\d:]+)?: .*too (deep|long)", bad["error"]["message"]), bad
        assert typo["error"] == {"line": 3, "col": 1, "message": "shader: y is not declared"}, typo
        (shots / "shader.png").write_bytes(fat("mtype", "::shader.png", image=image))

    def check_editor(log, image):
        assert '"ok":true' in log.rsplit("tgl run", 1)[1], log[-2000:]
        assert '"machine_code":true' in log.rsplit("tgl run", 2)[1] and '"machine_code":false' in log.rsplit("tgl run", 1)[1], log[-2000:]
        assert len({(shots / f"bench{i}.png").read_bytes() for i in (1, 2, 3, 4, 7)}) == 5
        assert b"gluPerspective" in fat("mtype", "::gl/new.c", image=image)

    glut = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 1",
        "key o+ctrl; sleep 0.5; key g; key ENTER; sleep 0.5; key g; key ENTER; sleep 0.6; key F5; wait running /sd/gl/glut.c; sleep 1; shot @glut0.png",
        "key x; sleep 0.4; key x; sleep 0.4; key SPACE; sleep 0.6; shot @glut1.png; key LEFT; sleep 0.6; shot @glut2.png; sleep 0.6; shot @glut3.png",
        "key q; sleep 0.8; shot @glut-back.png",
    ]

    def check_glut(log, image):
        pictures = [(shots / f"glut{i}.png").read_bytes() for i in range(4)]
        assert len(set(pictures[:3])) == 3 and pictures[2] == pictures[3], "GLUT keys and waiting"
        assert (shots / "glut-back.png").read_bytes() not in pictures

    with ThreadPoolExecutor() as pool:
        for job in [pool.submit(run, "shell", shell, check_shell), pool.submit(run, "glut", glut, check_glut), pool.submit(run, "editor", editor, check_editor),
                    pool.submit(run, "shaders", shaders, check_shaders)]:
            job.result()
    print("zcode_tinygl: shell reports, PNG, editor run, errors, completion, draft and shaders verified")
