"""Build a disposable avatar_sora replay fixture. Run from the CardputerOS root."""
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
DEST = ROOT/"build"/"shapo-reference"


def between(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def edit(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError(f"fixture needs updating at {old!r}")
    return text.replace(old, new)


def instrument(src):
    # Reuse the exact native raster loops, after input validation. The
    # fixture accepts only avatar_sora's opcodes, dimensions and immutable inputs.
    switch = src[src.index("    switch (op) {"):]
    cases = between(switch,"    case 16:", "    case 12:")
    cases += """    case 17: {
        const u32 *src=cmd->data;
        if (!mesh_draw(l,src,src[0]&65535,src[0]>>16,cmd->tiles,p[4],p[5],true,p[2],origin))
            probe.failed=1;
        break;
    }
    case 9: {
        const u32 *src=cmd->data;
        if (probe.baseline && !p[8]) sprite_original(l,src+1,src[0]&65535,src[0]>>16,p);
        else sprite_draw(l,src+1,src[0]&65535,src[0]>>16,p);
        break;
    }
"""
    cases += between(switch,"    case 4:", "    default: return JS_ThrowTypeError")
    cases = edit(cases,between(cases,"            if (argc<10)", "            int begin="),
                 """            const u8 *lut=cmd->data,*offsets=cmd->tiles;
            unsigned count=68;
            int stride=(u+3)/4;
""")
    cases = edit(cases,between(cases,"        if (argc!=8", "        int half="),"")
    cases = edit(cases,between(cases,"        if (src<1","        layer_t *s="),"")
    cases = edit(cases,'if (u<0 || u>320) return JS_ThrowRangeError(ctx,"Circle radius");','')
    cases = cases.replace("if (u<=0 || v<=0) return JS_UNDEFINED;", "if (u<=0 || v<=0) break;")
    probe = edit((HERE/"probe.h").read_text(),"        /* REPLAY_CASES */",cases)
    src = edit(src,"    switch (op) {","""    recorded_t *rec=NULL;
    if (!i && op==10) probe.pose=1;
    else if (!i) rec=record_op(p);
    switch (op) {""")
    src = edit(src,"        sprite_draw(l,src+1,w,h,p);","""        if (rec) rec->data=snapshot(src,len);
        sprite_draw(l,src+1,w,h,p);""")
    src = edit(src,"        if (!mesh_draw(l,tex,", """        if (rec && op==17) {
            rec->data=snapshot(tex,4+(size_t)w*h*4);
            rec->tiles=snapshot(xy,len);
        }
        if (!mesh_draw(l,tex,""")
    src = edit(src,"            unsigned count=len/128;","""            unsigned count=len/128;
            if (rec) {
                if (count!=68) probe.failed=1;
                rec->data=snapshot(lut,len);
            }""")
    src = edit(src,"                if (!offsets) return JS_EXCEPTION;","""                if (!offsets) return JS_EXCEPTION;
                if (rec) rec->tiles=snapshot(offsets,len);""")
    return edit(src,"/* Fixed arity",probe+"\n/* Fixed arity")


def main():
    # Always derive test sources from the originals. Only write under build/.
    DEST.mkdir(parents=True,exist_ok=True)
    if (ROOT/"build/ts").is_dir():
        shutil.copytree(ROOT/"build/ts",DEST/"build/ts",dirs_exist_ok=True)
    for item in ROOT.iterdir():
        if item.name.startswith(".") or item.name=="build":
            continue
        if item.is_dir():
            shutil.copytree(item,DEST/item.name,dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns(".git","__pycache__","node_modules"))
        elif item.is_file():
            shutil.copy2(item,DEST/item.name)
    for file in ("strip.cpp","examples.cpp"):
        shutil.copy2(HERE/file,DEST/"gui/shapo"/("ref_"+file))
    header=DEST/"lib/node/animation.h"
    with header.with_name("sprite.h").open("a") as f:
        f.write("\n"+(HERE/"sprite-original.h").read_text())
    header.write_text(instrument(header.read_text()))
    view=DEST/"lib/node/view.c"
    src=edit(view.read_text(),"v->anim.painting=true;", """v->anim.painting=true;
            probe.used=probe.count=probe.failed=probe.pose=0;""")
    view.write_text(edit(src,"    layer_t *l=&a->layer[0];","    compare_frame(a);\n    layer_t *l=&a->layer[0];"))
    demo=DEST/"examples/zclaw/avatar/demo.py"
    demo.write_text(demo.read_text().replace("18117","18128"))
    app=demo.parent/"Companion.js"
    # Seven replays can overrun the display interval indefinitely. Yield a
    # display tick between batches without advancing the measured time.
    src=edit(app.read_text(),"function animate(ctx,time){","""let sample=0,pausedAt=0;
function animate(ctx,time){
    if(index===2 && sample<=68 && sample%16===0 && pausedAt!==sample){
        pausedAt=sample;
        return;
    }""")
    app.write_text(edit(src,"const t=(time-origin)*.001;","const t=index===2?sample++/20:(time-origin)*.001;"))
    clouds=demo.parent/"shared/clouds.js"
    clouds.write_text(edit(clouds.read_text(),"crypto.getRandomValues(seedWord);","seedWord[0]=1234;"))


if __name__=="__main__":
    main()
