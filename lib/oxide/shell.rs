use crate::{Runtime, RuntimeConfig};
#[path = "io.rs"]
mod io;
#[allow(unsafe_op_in_unsafe_fn)]
#[path = "../node/search.rs"]
mod search;
use alloc::{boxed::Box, rc::Rc};
use frontend::engine::api::image::{DebugInfoMode, install_dynamic_compiler, publish_script};
use oxide_core::host::{Host, Monotonic, Stream};
use oxide_core::{ErrorKind, Handle, Throw, Value};

#[allow(unsafe_op_in_unsafe_fn)]
#[path = "../node/json_neon.rs"]
mod json_neon;

#[unsafe(no_mangle)]
unsafe extern "C" fn cz_json_run(p: *const u8, n: usize, ascii: bool) -> usize {
    let bytes = unsafe { core::slice::from_raw_parts(p, n) };
    if ascii {
        json_neon::neon_scan::<true>(bytes, 0)
    } else {
        json_neon::neon_scan::<false>(bytes, 0)
    }
}

unsafe extern "C" {
    fn oxide_wait(ms: i32) -> i32;
    fn oxide_memory(field: i32) -> usize;
    fn oxide_heap(total: bool) -> usize;
    fn oxide_cwd() -> *const core::ffi::c_char;
    fn oxide_entry() -> *const core::ffi::c_char;
    fn oxide_publish(n: i32, args: *const i32, label: *const u8, enabled: bool) -> bool;
    fn native_poll() -> i32;
    fn oxide_write(p: *const u8, n: usize);
    fn cz_time_us() -> u64;
    fn cz_wallclock() -> i64;
}

struct Terminal;
impl Host for Terminal {
    fn write(&mut self, _: Stream, bytes: &[u8]) {
        unsafe { oxide_write(bytes.as_ptr(), bytes.len()) }
    }
    fn now_ms(&mut self) -> f64 {
        unsafe { cz_wallclock() as f64 * 1000.0 }
    }
    fn performance_now_ms(&mut self) -> f64 {
        unsafe { cz_time_us() as f64 / 1000.0 }
    }
    fn monotonic(&mut self) -> Monotonic {
        Monotonic::new(|| unsafe { cz_time_us() * 1000 })
    }
    fn interrupt(&mut self) -> bool {
        unsafe { native_poll() != 0 }
    }
}

fn error(s: &str) -> i32 {
    Terminal.write(Stream::Stderr, s.as_bytes());
    Terminal.write(Stream::Stderr, b"\n");
    1
}

fn eval(rt: &mut Runtime, src: &[u8], path: &str) -> Result<Value, i32> {
    let debug = if path == "app.js" {
        DebugInfoMode::Full
    } else {
        DebugInfoMode::StripSource
    };
    let f = publish_script(rt, src, path, debug).map_err(|e| error(&e))?;
    rt.run_script(f).map_err(|e| error(&rt.print_value(e.0)))
}

// Own exactly one JS timer registry. The OS parks this thread until its
// deadline or an input/stop event; no worker or periodic polling loop.
fn init_events(rt: &mut Runtime) -> Result<Handle, i32> {
    let setup = eval(rt, include_bytes!("events.js"), "events.js")?;
    let setup = rt.hold(setup);
    let runtime = eval(rt, include_bytes!("../node/sd/runtime.js"), "runtime.js")?;
    let runtime = rt.hold(runtime);
    let queues = eval(
        rt,
        include_bytes!("../node/sd/task-queues.js"),
        "task-queues.js",
    )?;
    let queues = rt.hold(queues);
    let now = rt
        .native_cx()
        .new_host_function(
            "now",
            0,
            false,
            &[],
            Rc::new(|_, _| Ok(Value::number(Terminal.performance_now_ms()))),
        )
        .map_err(|_| error("Cannot install clock"))?;
    let now = rt.hold(Value::object(now));
    let mut string = |p: *const core::ffi::c_char| {
        let value = if p.is_null() {
            Value::UNDEFINED
        } else {
            let s = unsafe { core::ffi::CStr::from_ptr(p) }.to_string_lossy();
            rt.native_cx()
                .new_string(&s)
                .map_err(|_| error("Cannot allocate path"))?
        };
        Ok::<_, i32>(rt.hold(value))
    };
    let cwd = string(unsafe { oxide_cwd() })?;
    let entry = string(unsafe { oxide_entry() })?;
    let heap = rt
        .native_cx()
        .new_host_function(
            "heap",
            1,
            false,
            &[],
            Rc::new(|cx, call| {
                let total = call.arg(cx, 0).as_bool() == Some(true);
                Ok(Value::number(unsafe { oxide_heap(total) } as f64))
            }),
        )
        .map_err(|_| error("Cannot install heap stats"))?;
    let heap = rt.hold(Value::object(heap));
    let io = io::binding(rt)?;
    let io = rt.hold(io);
    let args = [runtime, queues, now, cwd, entry, heap, io].map(|h| rt.held(h));
    let dispatch = rt
        .call(rt.held(setup), Value::UNDEFINED, &args)
        .map_err(|e| error(&rt.print_value(e.0)))?;
    for h in [setup, runtime, queues, now, cwd, entry, heap, io] {
        rt.release(h);
    }
    let dispatch = rt.hold(dispatch);
    eval(rt, include_bytes!("../node/sd/bytes.js"), "bytes.js")?;
    eval(rt, include_bytes!("../node/sd/web-url.js"), "web-url.js")?;
    eval(
        rt,
        include_bytes!("../node/sd/web-events.js"),
        "web-events.js",
    )?;
    Ok(dispatch)
}

fn ui_init(rt: &mut Runtime) -> Result<Handle, i32> {
    let init = eval(rt, include_bytes!("../node/sd/ui.js"), "ui.js")?;
    let init = rt.hold(init);
    let publish = rt
        .native_cx()
        .new_host_function(
            "publish",
            9,
            false,
            &[],
            Rc::new(|cx, call| {
                let mut a = [0; 7];
                for (i, slot) in a.iter_mut().enumerate().take(call.argc()) {
                    *slot = cx.to_number(call.arg(cx, i))? as i32;
                }
                let mut text = cx.string_lossy(call.arg(cx, 7)).unwrap_or_default();
                text.push('\0');
                let enabled = call.arg(cx, 8).as_bool().unwrap_or(false);
                if !unsafe { oxide_publish(call.argc() as i32, a.as_ptr(), text.as_ptr(), enabled) }
                {
                    return Err(Throw(
                        cx.new_error(ErrorKind::Range, "Invalid widget")
                            .unwrap_or(Value::UNDEFINED),
                    ));
                }
                Ok(Value::UNDEFINED)
            }),
        )
        .map_err(|_| error("Cannot initialize UI"))?;
    let dispatch = rt
        .call(rt.held(init), Value::UNDEFINED, &[Value::object(publish)])
        .map_err(|e| error(&rt.print_value(e.0)))?;
    rt.release(init);
    Ok(rt.hold(dispatch))
}

// The caller holds the validated cache or literal until the last job finishes.
#[unsafe(no_mangle)]
unsafe extern "C" fn oxide_execute(ptr: *const u8, len: usize, cached: bool, gui: bool) -> i32 {
    let top = 0u8;
    frontend::set_floor(core::ptr::from_ref(&top).addr().saturating_sub(512 * 1024));
    // Let Oxide collect before refusing arena growth. Returning null from
    // GlobalAlloc for an infallible Rust allocation would panic the kernel.
    let mut config = RuntimeConfig::low_memory();
    config.options.heap.max_bytes = unsafe { oxide_memory(2) };
    let Ok(mut rt) = Runtime::with_config(config) else {
        return error("Oxide initialization failed");
    };
    rt.set_host(Box::new(Terminal));
    rt.set_track_rejections(true);
    install_dynamic_compiler(&mut rt);
    rt.backend_mode(1);
    if rt.install_print().is_err() {
        return error("Cannot install console");
    }
    let events = match init_events(&mut rt) {
        Ok(h) => h,
        Err(rc) => return rc,
    };
    let ui = if gui {
        match ui_init(&mut rt) {
            Ok(v) => Some(v),
            Err(rc) => return rc,
        }
    } else {
        None
    };
    let bytes = unsafe { core::slice::from_raw_parts(ptr, len) };
    let source = if cached {
        let Some(body) = rt.load_czc(bytes, 15) else {
            return error("Invalid CZC");
        };
        body.as_bytes()
    } else {
        bytes
    };
    let mut loading = match eval(&mut rt, source, "app.js") {
        Err(rc) => return rc,
        Ok(v) if rt.promise_state(v).is_some() => Some(rt.hold(v)),
        Ok(_) => None,
    };
    let mut prefer_io = true;
    let mut mounted = false;
    let mut entry = ui.is_some();
    let mut action = -1;
    loop {
        if Terminal.interrupt() {
            return 130;
        }
        // A tick callback may queue jobs; jobs may queue another tick batch.
        let event = rt.held(events);
        match rt.call(event, Value::UNDEFINED, &[]) {
            Err(e) => return error(&rt.print_value(e.0)),
            Ok(v) if v.as_bool() == Some(true) => continue,
            _ => {}
        }
        if rt.has_pending_jobs() {
            while rt.has_pending_jobs() {
                if Terminal.interrupt() {
                    return 130;
                }
                if let Err(e) = rt.run_pending_job() {
                    return error(&rt.print_value(e.0));
                }
            }
            continue;
        }
        rt.clear_kept_objects();
        // Async module evaluation shares the ordinary event loop. A timer
        // or worker can resume the entry before the first GUI frame.
        if let Some(h) = loading {
            let promise = rt.held(h);
            match rt.promise_state(promise) {
                Some((0, _)) => {}
                Some((2, reason)) => return error(&rt.print_value(reason)),
                _ => {
                    rt.release(h);
                    loading = None;
                }
            }
        }
        if !rt.unhandled_rejections().is_empty() {
            return error("Unhandled promise rejection");
        }
        if let Some(handler) = ui.filter(|_| loading.is_none() && (entry || action >= 0)) {
            let app = if entry {
                entry = false;
                match eval(&mut rt, b"globalThis.__czExports?.default", "entry.js") {
                    Ok(app) => app,
                    Err(rc) => return rc,
                }
            } else {
                Value::UNDEFINED
            };
            match rt.call(
                rt.held(handler),
                Value::UNDEFINED,
                &[Value::int32(action), app],
            ) {
                Err(e) => return error(&rt.print_value(e.0)),
                Ok(v) => mounted = v.as_bool() == Some(true),
            }
            action = -1;
            continue;
        }
        let active = mounted || unsafe { io::oxide_active() };
        if prefer_io {
            match io::complete(&mut rt, event) {
                Ok(true) => {
                    prefer_io = false;
                    continue;
                }
                Ok(false) => {}
                Err(rc) => return rc,
            }
        }
        let ms = match rt.call(event, Value::UNDEFINED, &[Value::bool(active)]) {
            Ok(v) => v.as_f64().unwrap_or(-1.0) as i32,
            Err(e) => return error(&rt.print_value(e.0)),
        };
        if !prefer_io && ms != 0 {
            match io::complete(&mut rt, event) {
                Ok(true) => continue,
                Ok(false) => {}
                Err(rc) => return rc,
            }
        }
        prefer_io = true;
        if ms < 0 && !active {
            if loading.is_some() {
                return error("Unsettled top-level await");
            }
            return match eval(
                &mut rt,
                b"process._emitExit?.() ?? process.exitCode",
                "exit.js",
            ) {
                Ok(code) => code.as_int32().unwrap_or(0),
                Err(rc) => rc,
            };
        }
        action = unsafe { oxide_wait(ms) };
    }
}
