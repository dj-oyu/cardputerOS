"""QEMU-only instrumentation, generated in a separate, disposable source tree."""
from pathlib import Path
import shutil

root = Path("build/hint-trace")
for directory in ("lib/oxide", "third_party/quickjs-oxide"):
    shutil.copytree(directory, root/directory, dirs_exist_ok=True, ignore=shutil.ignore_patterns("target"))

p = root/"third_party/quickjs-oxide/core/src/vm/interp/jit.rs"
s = p.read_text()
def patch(before, after):
    global s
    assert s.count(before) == 1, before
    s = s.replace(before, after)
patch("        facts.original = line;", """        facts.original = line;
        log(format!("UNIT row={} fn={:?} ops={} fields={} method={}", line, u.debug_name, facts.ops, facts.fields, facts.method));""")
patch("struct Wide {", """impl Drop for Wide {
    fn drop(&mut self) {
        if self.facts.fields != 0 {
            log(format!("SLOTS row={} hits={}",self.facts.original,self.slot_hits.get()));
        }
    }
}
struct Wide {
    slot_hits: Cell<u64>,""")
patch("            facts: f,", """            slot_hits: Cell::new(0),
            facts: f,""")
patch("        self.read_slot(i, w, &mut fail);", """        self.read_slot(i, w, &mut fail);
        // Only reached after all guards. x9/x10 are scratch, x8 holds the value.
        self.imm(9,w.slot_hits.as_ptr() as u64);
        self.words.extend([0xf940012a,0x9100054a,0xf900012a]); // ldr/add/str""")
p.write_text(s)
