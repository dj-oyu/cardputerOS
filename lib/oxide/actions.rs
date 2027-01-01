//! Only locally emitted integer expressions reach the compiler. Never splice
//! web responses, editor text, labels or arbitrary JS into the script.
use crate::{Runtime, RuntimeConfig};
use alloc::{format, string::String, vec::Vec};
use frontend::engine::api::image::compile_script_for_runtime;

fn expression(program: &str, state: i32) -> Option<String> {
    let mut stack = Vec::new();
    for (i, token) in program.split_ascii_whitespace().enumerate() {
        if i >= 23 {
            return None;
        }
        let term = match token {
            "x" => format!("({state})"),
            "+" | "-" | "*" | "%" | "/" | "<" | ">" | "==" => {
                let b: String = stack.pop()?;
                let a = stack.pop()?;
                format!("((({a}){token}({b}))|0)")
            }
            "?" => {
                let no = stack.pop()?;
                let yes = stack.pop()?;
                let cond = stack.pop()?;
                format!("({cond}?{yes}:{no})")
            }
            _ => format!("({})", token.parse::<i32>().ok()?),
        };
        stack.push(term);
    }
    if stack.len() == 1 { stack.pop() } else { None }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn oxide_step(p: *const u8, n: usize, x: i32, out: *mut i32) -> bool {
    // This runs inside a native call of the app's VM, on the same thread: keep
    // that VM's parser floor. Integer expressions never re-enter the VM, so
    // this runtime needs no stack budget of its own.
    let Ok(program) = core::str::from_utf8(unsafe { core::slice::from_raw_parts(p, n) }) else {
        return false;
    };
    let Some(src) = expression(program, x) else { return false };
    let Ok(mut rt) = Runtime::with_config(RuntimeConfig::low_memory()) else { return false };
    rt.backend_mode(1);
    let Ok(f) = compile_script_for_runtime(&mut rt, src.as_bytes(), "action.js") else {
        return false;
    };
    let Ok(v) = rt.run_script(f) else { return false };
    let Some(result) = v.as_int32() else { return false };
    unsafe { *out = result };
    true
}
