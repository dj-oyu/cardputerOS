"""Instrument only the disposable six.py build."""
from pathlib import Path
import shutil

root = Path("build/hint-trace")
vm = root / "third_party/quickjs-oxide/core/src/vm"
jit = vm / "interp/jit.rs"


def after(path, key, suffix, start=""):
    s = path.read_text()
    i = s.index(key, s.index(start)) + len(key)
    path.write_text(s[:i] + suffix + s[i:])


after(root/"six.c", "static unsigned mask;", '''
static unsigned current_route=10;
unsigned long profile_route(void){return current_route;}
static const char * const route_names[]={
 "/ping","/edit","/num","/field","/method","/f","/i","/u","/wrong","/verify"
};''')
p = root/"six.c"
s = p.read_text()
key = "u64 t=cz_time_us();bool ok=invoke_app(app,s,len,n,&x);elapsed+=cz_time_us()-t;"
assert s.count(key) == 1
p.write_text(s.replace(key, "for(current_route=0;current_route<10 && strcmp(s,route_names[current_route]);current_route++){} "+key+"current_route=10;"))
shutil.copy("tests/oxide/calls.rs", jit.with_suffix("")/"calls.rs")
after(jit, "mod scalar;", "\npub(super) mod calls;")
after(jit, "pub(crate) struct Cache {", "\n    profile: calls::Profile,")
after(jit, "pub(crate) fn report(&self) {", "\n        self.profile.dump();")
after(jit, "facts.original = line;", "\n        calls::describe(self, u, facts);")
after(jit, "            labels.push(a.words.len());", """
            if calls::is_call(i.op) {
                assert!(unit.code[pc].op == i.op && unit.code[pc].b == i.b && unit.code[pc].c == i.c);
                a.call(calls::probe,pc,0,None);
            }""")
s = jit.read_text()
i = s.index("self.branch(pc + 1);", s.index("    fn method_call("))
jit.write_text(s[:i]+"self.call(calls::success,pc,0,None);\n        "+s[i:])
after(vm/"interp.rs", "let unit = cx.unit(unit_id);", "\n            jit::calls::implicit(cx,&unit,argc);", "fn call_from_rust(")
