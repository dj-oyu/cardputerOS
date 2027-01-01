use super::*;
use alloc::{sync::Arc, vec::Vec};
use core::{cell::UnsafeCell, time::Duration};
use oxide_core::heap::{
    buffer::{SharedBytes, Store},
    object::{InternalData, InternalTag},
};
use oxide_core::vm::waiter::{WaitLocation, WaitOutcome, Waiter};

unsafe extern "C" {
    fn ow_spawn(
        source: *const u8,
        len: usize,
        data: *const u8,
        size: usize,
        shared: *mut u8,
        file: bool,
        diagnostic: *mut u8,
    ) -> i32;
    fn ow_control(op: i32, id: i32, p: *mut u8, n: usize, deadline: u64) -> i32;
    fn ow_lock() -> u64;
    fn ow_unlock(f: u64);
    fn ow_core() -> i32;
    fn ow_pose(rows: *mut f32, count: i32, phase: f32) -> bool;
    fn ow_pixels(w: i32, h: i32, n: *mut usize) -> *mut u8;
    fn ow_mesh(
        tex: *const u8,
        tn: usize,
        xy: *const u8,
        xn: usize,
        cols: i32,
        rows: i32,
        mirror: bool,
    ) -> bool;
}

fn ctl(op: i32, id: i32) -> i32 {
    unsafe { ow_control(op, id, core::ptr::null_mut(), 0, 0) }
}

struct Guard(u64);
impl Guard {
    fn new() -> Self {
        Self(unsafe { ow_lock() })
    }
}
impl Drop for Guard {
    fn drop(&mut self) {
        unsafe { ow_unlock(self.0) }
    }
}
struct Coordinator(
    UnsafeCell<[Option<(WaitLocation, u64)>; 4]>,
    UnsafeCell<u64>,
);
// All access to registrations and ticket sequence is under the SMP lock.
unsafe impl Sync for Coordinator {}
static ORDER: Coordinator = Coordinator(UnsafeCell::new([None; 4]), UnsafeCell::new(0));
impl Waiter for Coordinator {
    fn seq_cst(&self, operation: &mut dyn FnMut()) {
        let _lock = Guard::new();
        operation()
    }
    fn wait(
        &self,
        location: WaitLocation,
        timeout: Option<Duration>,
        compare: &mut dyn FnMut() -> bool,
    ) -> WaitOutcome {
        let core = unsafe { ow_core() } as usize;
        let end = timeout.map_or(u64::MAX, |t| {
            unsafe { cz_time_us() }.saturating_add(t.as_micros().min(u64::MAX as u128) as u64)
        });
        {
            let _lock = Guard::new();
            if !compare() {
                return WaitOutcome::NotEqual;
            }
            unsafe {
                *self.1.get() += 1;
                (*self.0.get())[core] = Some((location, *self.1.get()));
            }
        }
        let mut stopped = false;
        loop {
            let now = unsafe { cz_time_us() };
            {
                let _lock = Guard::new();
                let slot = unsafe { &mut (*self.0.get())[core] };
                if slot.is_none() {
                    return WaitOutcome::Ok;
                }
                if stopped || now >= end {
                    *slot = None;
                    return WaitOutcome::TimedOut;
                }
            }
            stopped =
                unsafe { ow_control(2, 0, core::ptr::null_mut(), 0, end.min(now + 1000)) } == 0;
        }
    }
    fn notify(&self, location: WaitLocation, count: usize) -> usize {
        let _lock = Guard::new();
        let slots = unsafe { &mut *self.0.get() };
        let mut woke = 0;
        while woke < count {
            let Some((i, _)) = slots
                .iter()
                .enumerate()
                .filter_map(|(i, s)| s.filter(|v| v.0 == location).map(|v| (i, v.1)))
                .min_by_key(|v| v.1)
            else {
                break;
            };
            slots[i] = None;
            woke += 1;
        }
        woke
    }
}

// Parent keeps the final Arc until the resident has exited. Worker drops
// cannot run the allocator of the parent, even when its JS wrapper was GC'd.
type Stores = Vec<Arc<SharedBytes>>;
#[unsafe(no_mangle)]
unsafe extern "C" fn ow_drop_shared(p: *mut u8) {
    drop(unsafe { Box::from_raw(p.cast::<Stores>()) });
}
// The running interpreter borrows its static code store. Load these
// firmware-only modules through NativeCx, without re-entering Runtime or FS.
fn install_modules(rt: &mut Runtime) {
    use frontend::engine::api::core::compile::{compile_module, ModuleCompileError};
    use oxide_core::vm::{compile::CompileError, module::ModuleHost};
    rt.set_module_host(ModuleHost {
        normalize: |_, _, _, _| Err(CompileError::new(ErrorKind::Type, "Worker import")),
        load: |compiler, name, _| {
            let src = match name {
                "worker:elements" => concat!(include_str!("../node/sd/ui-elements.js"), "\n()"),
                "worker:ui" => concat!(include_str!("../node/sd/ui.js"), "\n(undefined,undefined,globalThis.UI.createElement)"),
                "worker:events" => include_str!("../node/sd/web-events.js"),
                _ => return Err(CompileError::new(ErrorKind::Type, "Worker module")),
            };
            compile_module(compiler, name, src.as_bytes(), DebugInfoMode::StripSource)
                .map(|(module, _)| module)
                .map_err(|e| match e {
                    ModuleCompileError::Core(e) => e,
                    ModuleCompileError::Front(_) => CompileError::new(ErrorKind::Syntax, name),
                })
        },
    });
}

fn setup_inner(rt: &mut Runtime, child: Option<(&Stores, &str)>, file: bool) -> Result<Handle, i32> {
    rt.set_waiter(&ORDER);
    rt.set_can_block(child.is_some());
    let init = builtin(rt, WORKERS)?;
    let init = rt.hold(init);
    let host = rt
        .native_cx()
        .new_host_function(
            "workerHost",
            1,
            false,
            &[],
            Rc::new(|cx, call| {
                let fail = || Throw(Value::UNDEFINED);
                let integer = |v: Value| {
                    v.as_f64()
                        .filter(|x| (*x as i32) as f64 == *x)
                        .map(|x| x as i32)
                };
                let op = call.arg(cx, 0).as_int32().ok_or_else(fail)?;
                if let 18..=20 = op {
                    let name = match op {
                        18 => "worker:elements",
                        19 => "worker:events",
                        _ => "worker:ui",
                    };
                    let p = cx.run_module(name)?;
                    return match cx.promise_state(p) {
                        Some((1, _)) => Ok(Value::UNDEFINED),
                        Some((2, reason)) => Err(Throw(reason)),
                        _ => Err(fail()),
                    };
                }
                if op == 12 {
                    let id = call.arg(cx, 1).as_object().ok_or_else(fail)?;
                    let phase = call.arg(cx, 2).as_f64().ok_or_else(fail)?;
                    let data = cx.array_buffer_bytes(id).ok_or_else(fail)?;
                    let len = data.len();
                    if len == 0 || len > 24 * 48 || len % 48 != 0 {
                        return Err(fail());
                    }
                    let mut pose = [0f32; 24 * 12];
                    unsafe {
                        core::ptr::copy_nonoverlapping(data.as_ptr(), pose.as_mut_ptr().cast(), len)
                    }
                    if !unsafe { ow_pose(pose.as_mut_ptr(), (len / 48) as i32, phase as f32) } {
                        return Err(fail());
                    }
                    cx.array_buffer_write(id, 0, unsafe {
                        core::slice::from_raw_parts(pose.as_ptr().cast(), len)
                    })?;
                    return Ok(Value::UNDEFINED);
                }
                if op == 13 {
                    let w = integer(call.arg(cx, 1)).ok_or_else(fail)?;
                    let h = integer(call.arg(cx, 2)).ok_or_else(fail)?;
                    if w < 1 || h < 1 || unsafe { ow_pixels(w, h, &mut 0) }.is_null() {
                        return Err(fail());
                    }
                    return Ok(Value::UNDEFINED);
                }
                if op == 14 {
                    let t = call.arg(cx, 1).as_object().ok_or_else(fail)?;
                    let x = call.arg(cx, 2).as_object().ok_or_else(fail)?;
                    let cols = integer(call.arg(cx, 3)).ok_or_else(fail)?;
                    let rows = integer(call.arg(cx, 4)).ok_or_else(fail)?;
                    let mirror = call.arg(cx, 5).as_bool().unwrap_or(false);
                    let tex = cx.array_buffer_bytes(t).ok_or_else(fail)?;
                    let xy = cx.array_buffer_bytes(x).ok_or_else(fail)?;
                    if !unsafe {
                        ow_mesh(
                            tex.as_ptr(),
                            tex.len(),
                            xy.as_ptr(),
                            xy.len(),
                            cols,
                            rows,
                            mirror,
                        )
                    } {
                        return Err(fail());
                    }
                    return Ok(Value::UNDEFINED);
                }
                if op == 15 {
                    let dest = call.arg(cx, 1).as_object().ok_or_else(fail)?;
                    let offset = integer(call.arg(cx, 2)).ok_or_else(fail)? as usize;
                    let mut n = 0;
                    let p = unsafe { ow_pixels(0, 0, &mut n) };
                    if p.is_null() {
                        return Err(fail());
                    }
                    let bytes = unsafe { core::slice::from_raw_parts_mut(p, n) };
                    // Mesh sampler keeps B,R,G,A in lane order. Publish as a BGRA sprite.
                    for pixel in bytes.chunks_exact_mut(4) {
                        pixel.swap(1, 2)
                    }
                    let result = cx.array_buffer_write(dest, offset, bytes);
                    for pixel in bytes.chunks_exact_mut(4) {
                        pixel.swap(1, 2)
                    }
                    result?;
                    return Ok(Value::UNDEFINED);
                }
                if op == 16 {
                    let src = call.arg(cx, 1).as_object().ok_or_else(fail)?;
                    let at = integer(call.arg(cx, 2)).ok_or_else(fail)? as usize;
                    let dst = call.arg(cx, 3).as_object().ok_or_else(fail)?;
                    let off = integer(call.arg(cx, 4)).ok_or_else(fail)? as usize;
                    let n = integer(call.arg(cx, 5)).ok_or_else(fail)? as usize;
                    if n > 320 * 170 * 4
                        || off.checked_add(n).is_none()
                        || at.checked_add(n).is_none()
                    {
                        return Err(fail());
                    }
                    let mut scratch = [0u8; 2048];
                    for i in (0..n).step_by(2048) {
                        let buf = &mut scratch[..2048.min(n - i)];
                        cx.array_buffer_read(src, at + i, buf)?;
                        cx.array_buffer_write(dst, off + i, buf)?;
                    }
                    return Ok(Value::UNDEFINED);
                }
                if op == 10 || op == 17 {
                    if ctl(0, 0) != 0 || call.argc() > 11 {
                        return Err(fail());
                    }
                    let source = cx.string_lossy(call.arg(cx, 1)).ok_or_else(fail)?;
                    let data = cx.string_lossy(call.arg(cx, 2)).ok_or_else(fail)?;
                    let mut shared = Box::new(Stores::new());
                    for i in 3..call.argc() {
                        let id = call.arg(cx, i).as_object().ok_or_else(fail)?;
                        if cx.heap().internal_tag(id) != InternalTag::SharedArrayBuffer {
                            return Err(fail());
                        }
                        let InternalData::Buffer(b) = &cx.heap().internal(id).data else {
                            return Err(fail());
                        };
                        let Store::Shared(bytes) = &b.store else {
                            return Err(fail());
                        };
                        if b.max.is_some() {
                            return Err(fail());
                        }
                        shared.push(bytes.clone());
                    }
                    let p = Box::into_raw(shared).cast();
                    let mut diagnostic = [0u8; 256];
                    let id = unsafe {
                        ow_spawn(
                            source.as_ptr(),
                            source.len(),
                            data.as_ptr(),
                            data.len(),
                            p,
                            op == 17,
                            diagnostic.as_mut_ptr(),
                        )
                    };
                    if id < 0 {
                        unsafe { ow_drop_shared(p) }
                        if diagnostic[0] != 0 {
                            let n = diagnostic
                                .iter()
                                .position(|&b| b == 0)
                                .unwrap_or(diagnostic.len());
                            return cx
                                .new_string(&alloc::string::String::from_utf8_lossy(
                                    &diagnostic[..n],
                                ))
                                .map_err(|_| fail());
                        }
                    }
                    return Ok(Value::int32(id));
                }
                if op == 11 {
                    return Ok(Value::number(unsafe { cz_time_us() } as f64 / 1000.));
                }
                if op == 2 {
                    let deadline = call.arg(cx, 1).as_f64().ok_or_else(fail)?;
                    return Ok(Value::bool(
                        unsafe {
                            ow_control(2, 0, core::ptr::null_mut(), 0, (deadline * 1000.) as u64)
                        } != 0,
                    ));
                }
                let id = integer(call.arg(cx, 1)).unwrap_or(0);
                if op == 4 {
                    let s = cx.string_lossy(call.arg(cx, 2)).ok_or_else(fail)?;
                    return Ok(Value::int32(unsafe {
                        ow_control(4, id, s.as_ptr().cast_mut(), s.len(), 0)
                    }));
                }
                if op == 5 || op == 7 {
                    let mut buf = [0u8; 4096];
                    let n = unsafe { ow_control(op, id, buf.as_mut_ptr(), buf.len(), 0) };
                    if n <= 0 {
                        return Ok(Value::UNDEFINED);
                    }
                    return cx
                        .new_string(&alloc::string::String::from_utf8_lossy(&buf[..n as usize]))
                        .map_err(|_| fail());
                }
                Ok(Value::int32(ctl(op, id)))
            }),
        )
        .map_err(|_| error("worker binding"))?;
    let host = rt.hold(Value::object(host));
    let data = rt
        .native_cx()
        .new_string(child.map_or("", |c| c.1))
        .map_err(|_| error("worker data"))?;
    let callback = rt
        .call(rt.held(init), Value::UNDEFINED, &[rt.held(host), data, Value::int32(file as i32)])
        .map_err(|e| error(&rt.print_value(e.0)))?;
    rt.release(init);
    rt.release(host);
    let cb = rt.hold(callback);
    if let Some((stores, _)) = child {
        for (i, bytes) in stores.iter().enumerate() {
            rt.call_agent_callback(rt.held(cb), bytes.clone(), None, i as f64)
                .map_err(|e| error(&rt.print_value(e.0)))?;
        }
    }
    Ok(cb)
}
pub(super) fn setup(rt: &mut Runtime, child: Option<(&Stores, &str)>) -> Result<(), i32> {
    let h = setup_inner(rt, child, false)?;
    rt.release(h);
    Ok(())
}

fn worker(stores: &Stores, source: &[u8], data: &str, pinned: Option<&[u8]>) -> Result<(), i32> {
    let top = 0u8;
    frontend::set_floor(core::ptr::from_ref(&top).addr().saturating_sub(crate::PARSER_STACK));
    let mut config = RuntimeConfig::low_memory();
    config.options.native_stack_budget = crate::NATIVE_STACK;
    config.options.heap.max_bytes = 2 * 1024 * 1024;
    let mut rt = Runtime::with_config(config).map_err(|_| error("worker VM"))?;
    rt.set_host(Box::new(Terminal));
    rt.backend_mode(1);
    if pinned.is_some() {
        install_modules(&mut rt);
    }
    let dispatch = setup_inner(&mut rt, Some((stores, data)), pinned.is_some())?;
    let step = |rt: &mut Runtime, mode: i32| {
        rt.call(rt.held(dispatch), Value::UNDEFINED, &[Value::int32(mode)])
            .map_err(|e| error(&rt.print_value(e.0)))
    };
    step(&mut rt, -1)?;
    ctl(3, 0);
    rt.set_track_rejections(true);
    let value = match pinned {
        Some(image) => run_entry(&mut rt, source, Some(image))?,
        None => eval(&mut rt, source, "worker.js")?,
    };
    let mut loading = rt.promise_state(value).map(|_| rt.hold(value));
    loop {
        if Terminal.interrupt() {
            return Err(130);
        }
        while rt.has_pending_jobs() {
            if Terminal.interrupt() {
                return Err(130);
            }
            if let Err(e) = rt.run_pending_job() {
                return Err(error(&rt.print_value(e.0)));
            }
        }
        if let Some(h) = loading {
            match rt.promise_state(rt.held(h)) {
                Some((0, _)) => {}
                Some((2, reason)) => return Err(error(&rt.print_value(reason))),
                _ => {
                    rt.release(h);
                    loading = None;
                }
            }
        }
        if !rt.unhandled_rejections().is_empty() {
            return Err(error("Unhandled promise rejection"));
        }
        if step(&mut rt, -2)?.as_bool() != Some(true) && !rt.has_pending_jobs() {
            if loading.is_some() {
                return Err(error("Unsettled worker entry"));
            }
            break;
        }
    }
    Ok(())
}
#[unsafe(no_mangle)]
unsafe extern "C" fn ow_execute(
    shared: *const Stores,
    p: *const u8,
    len: usize,
    d: *const u8,
    n: usize,
    file: bool,
    image: *const u8,
    image_len: usize,
) -> i32 {
    let src = unsafe { core::slice::from_raw_parts(p, len) };
    let data = unsafe { core::slice::from_raw_parts(d, n) };
    worker(
        unsafe { &*shared },
        src,
        core::str::from_utf8(data).unwrap_or("null"),
        file.then(|| {
            if image_len == 0 {
                &[][..]
            } else {
                unsafe { core::slice::from_raw_parts(image, image_len) }
            }
        }),
    )
    .err()
    .unwrap_or(0)
}
