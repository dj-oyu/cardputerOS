use crate::{Runtime, RuntimeConfig};
use alloc::{boxed::Box, format};
use frontend::engine::api::image::{compile_script_for_runtime, install_dynamic_compiler};
use oxide_core::{Handle, Value};
unsafe extern "C" {
    fn report(s: *const u8);
}
fn say(s: &str) {
    unsafe { report(format!("{s}\0").as_ptr()) }
}
struct App {
    rt: Runtime,
    handler: Handle,
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn start_app(ptr: *const u8, len: usize, mode: i32) -> *mut u8 {
    let top = 0u8;
    frontend::set_floor(core::ptr::from_ref(&top).addr().saturating_sub(crate::PARSER_STACK));
    let mut config = RuntimeConfig::low_memory();
    config.options.native_stack_budget = crate::NATIVE_STACK;
    let mut rt = Runtime::with_config(config).unwrap();
    install_dynamic_compiler(&mut rt);
    rt.backend_mode(1);

    let buf = unsafe { core::slice::from_raw_parts(ptr, len) };
    let Some(body) = rt.load_czc(buf, mode as u8) else {
        return core::ptr::null_mut();
    };
    let js = format!("{body}\nglobalThis.route;\n");
    let src = js.as_bytes();
    let file = "app.js";
    let f = match compile_script_for_runtime(&mut rt, src, file) {
        Ok(f) => f,
        Err(e) => {
            say(&e);
            return core::ptr::null_mut();
        }
    };
    let v = match rt.run_script(f) {
        Ok(v) => v,
        Err(e) => {
            say(&rt.print_value(e.0));
            return core::ptr::null_mut();
        }
    };

    let handler = rt.hold(v);
    Box::into_raw(Box::new(App { rt, handler })).cast()
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn invoke_app(
    ptr: *mut u8,
    p: *const u8,
    len: usize,
    n: i32,
    out: *mut i32,
) -> bool {
    let app = unsafe { &mut *ptr.cast::<App>() };
    let rt = &mut app.rt;
    let f = rt.held(app.handler);
    let Ok(path) = core::str::from_utf8(unsafe { core::slice::from_raw_parts(p, len) }) else {
        return false;
    };
    let Ok(arg) = rt.new_string(path) else {
        return false;
    };
    match rt.call(f, Value::UNDEFINED, &[arg, Value::int32(n)]) {
        Ok(v) => {
            if let Some(x) = v.as_int32() {
                unsafe { *out = x };
                true
            } else {
                say(&rt.print_value(v));
                false
            }
        }
        Err(e) => {
            say(&rt.print_value(e.0));
            false
        }
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn stop_app(ptr: *mut u8) {
    let mut app = unsafe { Box::from_raw(ptr.cast::<App>()) };
    app.rt.native_report();
    app.rt.release(app.handler);
}
