// QEMU-only. State belongs to the measured VM. No JS values are kept alive.
use super::*;
use alloc::collections::BTreeMap;

unsafe extern "C" {
    fn profile_route() -> usize;
}

#[derive(Default)]
pub(super) struct Profile {
    // Caller, PC, JS target, native target + 1, actual argument count.
    calls: BTreeMap<(u32, usize, u32, usize, usize), [usize; 11]>,
    hits: BTreeMap<(u32, usize), [usize; 10]>,
}

impl Profile {
    pub(super) fn dump(&self) {
        for ((row, pc, dst, native, argc), counts) in &self.calls {
            let name = if *native == 0 {
                String::from("-")
            } else {
                format!("{:?}", Native::ALL[*native - 1])
            };
            log(format!("EDGE {row} {pc} {dst} {name} {argc} {counts:?}"));
        }
        for ((row, pc), counts) in &self.hits {
            log(format!("INLINE {row} {pc} {counts:?}"));
        }
    }
}

pub(super) fn describe(cache: &Cache, u: &CodeUnit, f: Facts) {
    let c = &u.code;
    let methods = c.iter().filter(|i| i.op == Opcode::CallMethod).count();
    let first = c.first().unwrap();
    let last = c.last().unwrap();
    let head = first.b == 1
        && first.c == 2
        && first.a > 2
        && matches!(first.op, Opcode::Add | Opcode::Sub);
    let ret = last.op == Opcode::Return && last.a == first.a;
    let chain = c[1..]
        .iter()
        .rev()
        .skip(1)
        .all(|i| i.a == first.a && i.b == i.a && immediate(i.op));
    let supported = c[..c.len() - 1].iter().all(|i| f.supports(i.op));
    log(format!(
        "BODY {} {} {} {} {} {} {} {} {} {} {} {} {} {:?}",
        f.original,
        c.len(),
        methods,
        f.method,
        f.ops,
        f.fields,
        u.parameter_count,
        u.handlers().len(),
        u.spill_slots,
        head as u8,
        ret as u8,
        chain as u8,
        supported as u8,
        u.debug_name
    ));
    for (pc, i) in c.iter().enumerate() {
        if is_call(i.op) {
            let (line, col) = u.position(pc as u32).unwrap_or_default();
            if let Some(h) = cache.call_hint(f.original, u, pc) {
                log(format!("CALLHINT {} {pc} {line} {col} {}", f.original, h.target));
            }
            log(format!(
                "CALLPC {} {} {} {} {}",
                f.original,
                pc,
                i.op.name(),
                col,
                i.b
            ));
        }
    }
}

pub(super) fn is_call(op: Opcode) -> bool {
    use Opcode::*;
    matches!(
        op,
        Call | CallMethod | New | TailCall | TailCallMethod | CallSpread | NewSpread
    )
}

// Count before any specialized implementation can skip the dispatch helper.
pub(super) extern "C" fn probe(st: &mut State, pc: usize, _: u64) -> u32 {
    let route = unsafe { profile_route() };
    if route >= 10 {
        return 0;
    }
    let i = st.unit.code[pc];
    let base = top_frame(&st.cx.heap.vm.frames).base as usize;
    let method = matches!(i.op, Opcode::CallMethod | Opcode::TailCallMethod);
    let slot = base + i.b as usize + method as usize;
    let regs = &st.cx.heap.vm.registers;
    let function = regs[slot];
    let argc = i.c as usize;
    let ints = argc == 2
        && !matches!(i.op, Opcode::New | Opcode::NewSpread | Opcode::CallSpread)
        && regs[slot + 1].as_int32().is_some()
        && regs[slot + 2].as_int32().is_some();
    let (target, native) = match callee(st.cx.heap, function) {
        Callee::Bytecode(_, id) => {
            let unit = st.cx.unit(st.cx.heap.bytecode_unit(id));
            (st.cx.heap.vm.jit.mapped_row(unit.definition()), 0)
        }
        Callee::Native(n) => (0, n as usize + 1),
        _ => (0, 0),
    };
    let jit = &mut st.cx.heap.vm.jit;
    let row = jit.mapped_row(st.unit.definition());
    let counts = jit
        .profile
        .calls
        .entry((row, pc, target, native, argc))
        .or_default();
    counts[route] += 1;
    counts[10] += ints as usize;
    0
}

// Calls made by the VM on behalf of JS, e.g. class field initializers.
// No source PC is implied by such a frame, so use a separate sentinel.
pub(in crate::vm::interp) fn implicit(cx: &mut Cx, target: &CodeUnit, argc: usize) {
    let route = unsafe { profile_route() };
    if route >= 10 {
        return;
    }
    let Some(frame) = cx.heap.vm.frames.last() else {
        return;
    };
    let parent = cx.unit(frame.unit);
    let row = cx.heap.vm.jit.mapped_row(parent.definition());
    let jit = &mut cx.heap.vm.jit;
    let dst = jit.mapped_row(target.definition());
    jit.profile
        .calls
        .entry((row, usize::MAX, dst, 0, argc))
        .or_default()[route] += 1;
}

pub(super) extern "C" fn success(st: &mut State, pc: usize, _: u64) -> u32 {
    let route = unsafe { profile_route() };
    if route < 10 {
        let jit = &mut st.cx.heap.vm.jit;
        let row = jit.mapped_row(st.unit.definition());
        jit.profile.hits.entry((row, pc)).or_default()[route] += 1;
    }
    0
}
