"""Build-only instrumentation for comparing capacity policies in one QEMU kernel."""
from pathlib import Path
import runpy
import sys

runpy.run_path("tests/oxide/trace-hints.py")
root = Path("build/hint-trace")
src = root/"third_party/quickjs-oxide/core/src"
heap = src/"heap"
if "--timing" in sys.argv:
    # Keep the two policy switches, omit guard counters from timed runs.
    import shutil
    shutil.copytree("third_party/quickjs-oxide/core/src", src, dirs_exist_ok=True)

def replace(path, before, after):
    text = path.read_text()
    assert text.count(before) == 1, before
    path.write_text(text.replace(before, after))

def append(path, code):
    with path.open("a") as out:
        out.write("\n"+code+"\n")

append(src/"vm/mod.rs", "pub(crate) use interp::jit::{heap_event, pre_gc, record_growth, always_revoke};")
append(src/"vm/interp/jit.rs", """
unsafe extern "C" {
    fn bench_grew(bytes:usize);
    fn bench_always_revoke() -> u32;
    fn bench_pre_gc() -> u32;
    fn bench_event(k:usize, a:usize, b:usize, c:usize, d:usize);
}
pub(crate) fn record_growth(bytes:usize) { unsafe { bench_grew(bytes) } }
pub(crate) fn always_revoke() -> bool { unsafe { bench_always_revoke()!=0 } }
pub(crate) fn pre_gc() -> bool { unsafe { bench_pre_gc()!=0 } }
pub(crate) fn heap_event(k:usize, a:usize, b:usize, c:usize, d:usize) {
    unsafe { bench_event(k,a,b,c,d); }
}""")

arena = heap/"arena.rs"
values = heap/"values.rs"
engine = root/"lib/oxide/engine.rs"
replace(engine, "    install_dynamic_compiler(&mut rt);",
        """    rt.heap_mut().gc_mut().set_retain_field_capacity(unsafe { bench_keep() != 0 });
    install_dynamic_compiler(&mut rt);""")
append(engine, 'unsafe extern "C" { fn bench_keep() -> u32; }')

# Bit 3 reproduces invalidation on every resize, including in-place changes.
for path, vec in [(arena, "records"), (values, "values")]:
    condition = f"self.{vec}.as_ptr().addr() != old_base"
    text = path.read_text()
    assert text.count(condition) == 2
    extra = "T::HEADER && " if path == arena else ""
    path.write_text(text.replace(condition, f"{condition} || ({extra}crate::vm::always_revoke())"))

# Only collect at the rooted allocation safepoint, never inside Vec growth.
gc = heap/"gc.rs"
replace(gc, "    /// The allocation safepoint.", """
    #[inline]
    fn bench_growth(&self, need: &Need) -> usize {
        let room = &self.gc.room;
        let header = need.objects != 0 && self.objects.growth_for(need.objects, room) != 0;
        let values = need.values != [0, 0] && self.values.growth_for(need, room) != 0;
        header as usize | ((values as usize) << 1)
    }

    /// The allocation safepoint.""")
replace(gc, "if allocated < self.gc.room.threshold && !self.gc.always_slow() {",
        """if allocated < self.gc.room.threshold && !self.gc.always_slow()
            && !(crate::vm::pre_gc() && self.bench_growth(need) != 0) {""")
report = "" if "--timing" in sys.argv else """
            if growth != 0 {
                crate::vm::heap_event(9, growth, self.bench_growth(need), collect as usize, over_cap as usize);
            }"""
replace(gc, """if collect || over_cap {
            self.collect_keeping(keep);""", """let growth = if crate::vm::pre_gc() { self.bench_growth(need) } else { 0 };
        if collect || over_cap || growth != 0 {
            self.collect_keeping(keep);""" + report)

# Count actual capacity added during requests, excluding the side bitmaps.
for path, vec, old, unit, condition in [
    (arena, "records", "old", "unit", "T::HEADER"),
    (values, "values", "before", "8", "true"),
]:
    line, = [s for s in path.read_text().splitlines() if f"self.{vec}.reserve_exact(" in s]
    replace(path, line, line + f"""
            if {condition} {{ crate::vm::record_growth((self.{vec}.capacity() - {old}) * {unit}); }}""")

if "--timing" not in sys.argv:
    replace(arena, "self.free_count += freed;", """if T::HEADER {
                crate::vm::heap_event(8,self.free_count,freed,self.live_count,self.records.len());
            }
            self.free_count += freed;""")
    replace(arena, "let Some(target) = room.shrink_target(capacity, end, unit) else {",
            """if T::HEADER { crate::vm::heap_event(1,self.live_count,end,self.records.len(),capacity); }
        let Some(target) = room.shrink_target(capacity, end, unit) else {""")
    replace(arena, "self.free_count -= 1;\n                let index", """self.free_count -= 1;
                if T::HEADER && self.free_count==0 {
                    crate::vm::heap_event(2,self.live_count,self.records.len(),self.records.capacity(),0);
                }
                let index""")
    replace(arena, "let old = self.records.capacity();", """let old = self.records.capacity();
            if T::HEADER { crate::vm::heap_event(3,self.free_count,self.records.len(),old,self.live_count); }""")
    replace(values, "let before = self.values.capacity();", """let before = self.values.capacity();
            crate::vm::heap_event(4,self.free_slots,len as usize,start as usize,before);""")
    replace(values, "let mut at = len;", """let mut at = len;
        let end = previous_bit(&bits,len,false).map_or(0,|i|i+1);
        let capacity = self.values.capacity();""")
    replace(values, "if room.compact_growth && self.values.len() < len {",
            """crate::vm::heap_event(5,self.values.len()-self.free_slots,end,len,capacity);
        if room.compact_growth && self.values.len() < len {""")
    for path, vec, kind, condition in [(arena,"records",6,"T::HEADER"),(values,"values",7,"true")]:
        for op in ["reserve_exact", "shrink_to"]:
            line, = [s for s in path.read_text().splitlines() if f"self.{vec}.{op}(" in s]
            replace(path,line,f"""let base=self.{vec}.as_ptr() as usize;
let prior=self.{vec}.capacity();
{line}
if {condition} {{ crate::vm::heap_event({kind},prior,self.{vec}.capacity(),base,self.{vec}.as_ptr() as usize); }}""")

# Bit 2 selects the former GlobalAlloc copy path for comparison only.
allocator = root/"lib/oxide/lib.rs"
append(allocator, 'unsafe extern "C" { fn bench_copy() -> u32; }')
replace(allocator, "        unsafe { oxide_resize(p, size) }", """
        if unsafe { bench_copy() } != 0 {
            let q = unsafe { take(size) };
            if !q.is_null() {
                unsafe {
                    core::ptr::copy_nonoverlapping(p, q, _layout.size().min(size));
                    give(p);
                }
            }
            return q;
        }
        unsafe { oxide_resize(p, size) }""")

bridge=root/"capacity.c"
bridge.write_text(Path("tests/oxide/bridge.c").read_text())
replace(bridge,"static size_t live,peak;",r"""static size_t live,peak;
static unsigned long events[1024][6],used,req,kept,elapsed,at30,at60;
static unsigned long added, samples;
static unsigned allowance;
void bench_grew(unsigned long bytes){if(req)added+=bytes;}
unsigned bench_pre_gc(void){return req && (kept & 2) && added>=allowance*1024ul;}
unsigned bench_always_revoke(void){return kept & 8;}
unsigned bench_copy(void){return kept & 4;}
unsigned bench_keep(void){return kept & 1;}
void bench_event(unsigned long k,unsigned long a,unsigned long b,unsigned long c,unsigned long d){
 if(req && used<1024){
   unsigned long *e=events[used++];
   e[0]=req;e[1]=k;e[2]=a;e[3]=b;e[4]=c;e[5]=d;
 }
}""")
replace(bridge," owner=c;peak=0;", """ owner=c;peak=0;used=req=elapsed=at30=at60=0;
 added=samples=allowance=0;
 if(argc>4 && JS_ToUint32(c,&allowance,v[4])){JS_FreeCString(c,s);owner=NULL;return JS_EXCEPTION;}
 kept=(argc>2 && JS_ToBool(c,v[2])) | ((argc>3 && JS_ToBool(c,v[3]))<<1)
      | ((argc>5 && JS_ToBool(c,v[5]))<<2)
      | ((argc>6 && JS_ToBool(c,v[6]))<<3);""")
replace(bridge," bool ok=invoke_app(app,s,len,n,&x);",""" req++;
 u64 t=cz_time_us();
 bool ok=invoke_app(app,s,len,n,&x);
 elapsed+=cz_time_us()-t;
 samples+=live;
 if(req==30)at30=live;
 if(req==60)at60=live;""")
replace(bridge," if(app)stop_app(app);",r""" cz_printk("CAP %lu %lu %lu %lu %lu %lu %lu %lu\n",kept,req,elapsed,at30,at60,(unsigned long)live,(unsigned long)peak,used);
 cz_printk("ROOM %u %lu %lu\n",allowance,added,samples);
 for(unsigned i=0;i<used;i++){
    unsigned long *e=events[i];
    cz_printk("EV %lu %lu %lu %lu %lu %lu\n",e[0],e[1],e[2],e[3],e[4],e[5]);
 }
 if(app)stop_app(app);""")

if "--retention" in sys.argv:
    # Append after the compiled source so CZC offsets are unchanged.
    replace(engine, r'let js = format!("{body}\nglobalThis.route;\n");', r'''let js = format!("{body}\n{}", r#"
    ((route) => (path, n) => {
        if (path !== "/!dense" && path !== "/!objects") return route(path, n);
        const a = [];
        if (path === "/!dense") {
            for (let i=0; i<n; i++) a.push(i);
            return a.length + a[n-1];
        }
        for (let i=0; i<n; i++) a.push({x:i, y:i+1});
        return a.length + a[n-1].y;
    })(globalThis.route);
"#);''')
    append(engine, r'''
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snapshot(ptr: *mut u8, stage: i32) {
    let app = unsafe { &mut *ptr.cast::<App>() };
    let rt = &mut app.rt;
    if stage < 0 { rt.heap_mut().collect(); }
    let m = rt.memory_report();
    say(&format!("AUX {} {} {} {} {} {} {}", stage, m.gc_workspace_bytes,
        m.vm_stack_bytes, m.roots_and_jobs_bytes, m.table_bytes, rt.heap().bytes(),
        m.arenas().iter().map(|(_, a)| a.reserved_bytes).sum::<usize>()));
    say(&format!("HEAP {} {} {} {} {} {} {}", stage, m.gc.collections,
        rt.heap().used_bytes(), m.objects.live, m.objects.reserved_bytes,
        m.values.used_slots, m.values.reserved_bytes));
}
''')
    replace(bridge, "static int remaining;", "#include <string.h>\nextern void snapshot(void*,int);\nstatic int remaining;")
    replace(bridge, " req++;", r"""
 if(len==6 && !memcmp(s,"/!snap",6)){
   JS_FreeCString(c,s);
   snapshot(app,n);
   cz_printk("RES %d %lu %lu %lu\n",n,(unsigned long)live,(unsigned long)peak,added);
   return JS_NewInt32(c,n);
 }
 req++;""")
