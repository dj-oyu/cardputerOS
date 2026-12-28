"""Prepare a single validated Hono CZC and six hint subsets in a disposable tree."""
import hashlib
from pathlib import Path
import runpy
import shutil
import sys

data = Path(sys.argv[1]).read_bytes()
if len(data) < 64 or len(data) > 1048576 or data[:8] != b"CZC1\x01\0\0\0":
    raise SystemExit("expected CZC1")
if hashlib.sha256(data[:32] + data[64:]).digest() != data[32:64]:
    raise SystemExit("CZC checksum")
args = sys.argv
sys.argv = args[:2]
runpy.run_path("tests/oxide/check-hints.py")
sys.argv = args
print("embedded CZC", hashlib.sha256(data).hexdigest())
root = Path("build/hint-trace")
if "--audit" in sys.argv:
    runpy.run_path("tests/oxide/trace-hints.py")
else:
    for directory in ("lib/oxide", "third_party/quickjs-oxide"):
        shutil.copytree(directory, root/directory, dirs_exist_ok=True, ignore=shutil.ignore_patterns("target"))
p = root/"third_party/quickjs-oxide/core/src/vm/interp/jit.rs"
s = p.read_text()
anchor = "            self.record_hint(line, name, slot, kind);"
assert s.count(anchor) == 1
p.write_text(s.replace(anchor, """            unsafe extern "C" { fn hint_mask() -> u32; }
            let bit = if slot == 0 && kind.starts_with("op.") { 1 }
                else if slot == 0 && kind.starts_with("field.") { 2 }
                else if slot == 0 && kind.starts_with("call.") { 4 }
                else if matches!(kind, "Float64Array" | "Int32Array" | "Uint32Array") { 8 }
                else { 16 };
            if unsafe { hint_mask() } & bit != 0 {
                self.record_hint(line, name, slot, kind);
            }"""))
s = Path("tests/oxide/bridge.c").read_text()
s = '#include <stdio.h>\n#include <string.h>\n'+s.replace('static size_t live,peak;', '''static size_t live,peak;
static u64 elapsed;
static unsigned mask;
unsigned hint_mask(void){return mask;}''')
anchor = " if(owner)close_app();\n if(argc<2)return JS_UNDEFINED;"
assert s.count(anchor) == 1
s = s.replace(anchor, ''' if(argc<2){
    size_t resident=live;
    if(!argc && owner) close_app();
    char msg[128];
    snprintf(msg,sizeof(msg),"%lu %lu %lu %lu",elapsed,resident,peak,live);
    elapsed=0;
    return JS_NewString(c,msg);
 }
 if(owner)close_app();
 elapsed=0;''')
s = s.replace(' bool ok=invoke_app(app,s,len,n,&x);',' u64 t=cz_time_us();bool ok=invoke_app(app,s,len,n,&x);elapsed+=cz_time_us()-t;')
s += '\nstatic const unsigned char fixture[]={\n'+',\n'.join(','.join(map(str,data[t:t+32])) for t in range(0,len(data),32))+'};\n'
s += '''int oxide_build_memory(const char *path,int mode,void **out){
 static const unsigned masks[]={0,1,2,4,8,31};
 if(mode!=15 || strlen(path)!=1 || *path<'A' || *path>'F')return -1;
 mask=masks[*path-'A'];
 *out=start_app((const char*)fixture,sizeof fixture,mode);
 return *out?0:-1;
}'''
if "--fields" in sys.argv:
    # F baseline, G field initializers, H also primitive charCodeAt.
    s = s.replace("8,31};", "8,31,63,127};").replace("*path>'F'", "*path>'H'")
    path = p.parent/"handlers.rs"
    code = path.read_text()
    key = "if method && insn.c == 1"
    assert code.count(key) == 1
    path.write_text(code.replace(key, """unsafe extern "C" { fn hint_mask() -> u32; }
                                if method && insn.c == 1 && unsafe { hint_mask() } & 64 != 0"""))
    path = p.parent/"jit/ctor.rs"
    code = path.read_text()
    key = "    if cx.heap.vm.jit.mode != 15"
    assert code.count(key) == 1
    path.write_text(code.replace(key, """    unsafe extern "C" { fn hint_mask() -> u32; }
    if unsafe { hint_mask() } & 32 == 0 || cx.heap.vm.jit.mode != 15"""))
(root/"six.c").write_text(s)
if "--calls" in sys.argv:
    runpy.run_path("tests/oxide/trace-calls.py")
