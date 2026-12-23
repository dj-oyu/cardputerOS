"""Build a QEMU-only instrumented QuickJS archive using the local build's flags."""
from pathlib import Path
import shlex, subprocess, sys
base, out = map(Path,sys.argv[1:])
here=Path(__file__).parent
q=base/'gen/lib_typescript/quickjs.c'
src=q.read_text()
pos=src.index('static JSValue JS_CallInternal(JSContext *caller_ctx')
a,b=src[:pos],src[pos:]
b=b.replace('opcode = *pc++','opcode = (prof_cz ? ++prof_cz->ops : 0, *pc++)',2)
b=b.replace('    if (js_poll_interrupts(caller_ctx))','''    unsigned prev_cz __attribute__((cleanup(restore_cz))) = parent_cz;
    ProfileNode *prof_cz=NULL;
    if (js_poll_interrupts(caller_ctx))''',1)
needle='b = p->u.func.function_bytecode;'
for resume in ("sf->cur_pc != b->byte_code_buf",0):
    i=b.index(needle,0 if resume else i)+len(needle)
    b=b[:i]+f'\n    prof_cz=enter_cz(caller_ctx,b,{resume});'+b[i:]
assert b.count('prof_cz=enter_cz')==2 and '++prof_cz->ops' in b
out.mkdir(parents=True,exist_ok=True)
(out/'quickjs.c').write_text(a+(here/'calls.inc').read_text()+'\n'+b)
cmd=shlex.split((base/'obj'/str(q.with_suffix('.c.o.cmd'))).read_text())
subprocess.run(cmd[:cmd.index('-MMD')]+['-c',out/'quickjs.c','-o',out/'quickjs.c.o'],check=True)
lib=out/'liblib_typescript.a'
lib.write_bytes((base/'lib'/lib.name).read_bytes())
subprocess.run(['aarch64-linux-gnu-ar','r',lib,out/'quickjs.c.o'],check=True)
