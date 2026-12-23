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
                    log(format!("GUARD row={} ic={} attempts={} hits={} cold={} epoch={} shape={} other={} icmiss={} gc={} arena={} values={} buffer={} relocated={}",self.facts.original,ic,attempts,hits,pair[2].get(),pair[3].get(),pair[4].get(),pair[5].get(),pair[6].get(),pair[7].get(),pair[8].get(),pair[9].get(),pair[10].get(),pair[11].get()));
                }
                total += hits;
            }
            log(format!("SLOTS row={} hits={}",self.facts.original,total));
        }
    }
}
struct Wide {
    slot_counts: Vec<[Cell<u64>;12]>,""")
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

# Sample on the slow side only. No safepoint separates the guard and fixed().
p = p.with_name("jit")/"opt.rs"
s = p.read_text()
patch("    if e.w1!=NONE || e.w0==ic::EMPTY_TAG || e.w0!=h.shape.0{", """    let pair = &w.slot_counts[index];
    let saved = w.access[index].data.get();
    let epoch = ABI_EPOCH.load(core::sync::atomic::Ordering::Relaxed);

    let why = if saved[0] == 0 { 2 } else if saved[0] != epoch { 3 }
        else if saved[3] as u32 != h.shape.0 { 4 } else { 5 };
    pair[why].set(pair[why].get()+1);
    if why == 3 {
        use crate::heap::buffer::{TRACE_ARENA, TRACE_VALUES, TRACE_BUFFER};
        for (counter, index) in [(&crate::heap::buffer::TRACE_GC,7),(&TRACE_ARENA,8),(&TRACE_VALUES,9),(&TRACE_BUFFER,10)] {
            if counter.load(core::sync::atomic::Ordering::Relaxed) >= saved[0] {
                pair[index].set(pair[index].get()+1);
            }
        }
        if saved[1]!=heap.objects.jit_base() || saved[2]!=heap.values.jit_base() {
            pair[11].set(pair[11].get()+1);
        }
    }
    if e.w1!=NONE || e.w0==ic::EMPTY_TAG || e.w0!=h.shape.0{
        pair[6].set(pair[6].get()+1);""")

p.write_text(s)
heap = root/"third_party/quickjs-oxide/core/src/heap"
# Track the last generation invalidated by each cause (causes may overlap).
for file, cause in [("arena", "ARENA"), ("gc", "GC"), ("values", "VALUES"),
                    ("../vm/typed", "BUFFER"), ("buffer", "BUFFER")]:
    p = heap/(file+".rs")
    s = p.read_text()
    prefix = "" if file == "buffer" else "crate::heap::buffer::"
    call = prefix + "invalidate_abi();"
    assert call in s
    s = s.replace(call, f"{prefix}TRACE_{cause}.store({prefix}ABI_EPOCH.load(core::sync::atomic::Ordering::Relaxed),core::sync::atomic::Ordering::Relaxed); {call}")
    if file == "buffer":
        declarations = "".join(f"pub(crate) static TRACE_{name}:core::sync::atomic::AtomicU64=core::sync::atomic::AtomicU64::new(0);\n"
                               for name in ("ARENA", "GC", "VALUES", "BUFFER"))
        patch("pub(crate) static ABI_EPOCH:", declarations+"pub(crate) static ABI_EPOCH:")
    p.write_text(s)
