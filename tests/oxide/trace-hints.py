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
        log(format!("UNIT row={} fn={:?} ops={} fields={} method={} args={:?}", line, u.debug_name, facts.ops, facts.fields, facts.method, h));
        for (pc,i) in u.code.iter().enumerate() {
            if i.op == Opcode::GetField && i.c != FIELD_NO_SITE {
                let pos = u.position(pc as u32);
                log(format!("SITE row={} ic={} src={} col={}",line,i.c,self.mapped_row(pos),pos.unwrap_or_default().1));
            }
        }""")
patch("struct Wide {", """impl Drop for Wide {
    fn drop(&mut self) {
        if self.facts.fields != 0 {
            let mut total = 0;
            for (ic,pair) in self.slot_counts.iter().enumerate() {
                let (attempts,hits) = (pair[0].get(),pair[1].get());
                if attempts != 0 {
                    log(format!("GUARD row={} ic={} attempts={} hits={}",self.facts.original,ic,attempts,hits));
                }
                total += hits;
            }
            log(format!("SLOTS row={} hits={}",self.facts.original,total));
        }
    }
}
struct Wide {
    slot_counts: Vec<[Cell<u64>;2]>,""")
patch("            facts: f,", """            slot_counts: (0..n).map(|_| Default::default()).collect(),
            facts: f,""")
patch("        self.read_slot(i, w, &mut fail);", """        let pair = &w.slot_counts[i.c as usize];
        self.imm(9,pair[0].as_ptr() as u64);
        self.words.extend([0xf940012a,0x9100054a,0xf900012a]);
        self.read_slot(i, w, &mut fail);
        // Only reached after all guards. x9/x10 are scratch, x8 holds the value.
        self.imm(9,pair[1].as_ptr() as u64);
        self.words.extend([0xf940012a,0x9100054a,0xf900012a]); // ldr/add/str""")
p.write_text(s)
