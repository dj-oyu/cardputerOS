//! One interpreter per libcz process, without shell or kernel JS bindings.
//! Oxide retains its AArch64 backend in the binary. Select its interpreter
//! and fail closed if the backend ever attempts to publish machine code.
use crate::{Runtime, RuntimeConfig};
use alloc::boxed::Box;
use core::ptr;
use core::sync::atomic::{AtomicBool, AtomicPtr, AtomicU64, Ordering};
use frontend::engine::api::image::{DebugInfoMode, publish_script};
use oxide_core::host::Host;

unsafe extern "C" {
    fn cz_time_us() -> u64;
    fn cz_yield();
}

#[unsafe(no_mangle)]
extern "C" fn publish_code(_words: *const u32, _bytes: usize) -> ! {
    unsafe { crate::cz_panic(c"Oxide EL0 native code disabled".as_ptr()) }
}

#[unsafe(no_mangle)]
extern "C" fn native_poll() -> i32 {
    1 // Always stop a native invocation.
}

#[unsafe(no_mangle)]
extern "C" fn report(_message: *const u8) {
    // Discard optional native diagnostics without dereferencing the pointer.
}

// The frontend stack floor belongs to a process. Guard it across yields.
static RUNNING: AtomicBool = AtomicBool::new(false);
static VM: AtomicPtr<Runtime> = AtomicPtr::new(ptr::null_mut());
static START: AtomicU64 = AtomicU64::new(0);
const BUDGET_US: u64 = 500_000;
const INVALID: i32 = -22;
const TIMEOUT: i32 = -110;

fn now() -> u64 {
    unsafe { cz_time_us() }
}

struct Budget {
    last_yield: u64,
}

impl Host for Budget {
    fn interrupt(&mut self) -> bool {
        let tick = now();
        if tick.wrapping_sub(self.last_yield) >= 4_000 {
            self.last_yield = tick;
            unsafe { cz_yield() };
        }
        tick.wrapping_sub(START.load(Ordering::Relaxed)) >= BUDGET_US
    }
}

// Only the main app thread calls these functions. The guard additionally
// rejects nested use while the interpreter is suspended at a yield.
fn take_vm() -> Option<Box<Runtime>> {
    let p = VM.swap(ptr::null_mut(), Ordering::Relaxed);
    if p.is_null() {
        None
    } else {
        Some(unsafe { Box::from_raw(p) })
    }
}

fn eval(src: &[u8]) -> Result<i32, i32> {
    let top = 0u8;
    // Reserve space for the entry frames and error handling on the
    // 256 KiB main thread. VM re-entry uses its own stack budget.
    frontend::set_floor(core::ptr::from_ref(&top).addr().saturating_sub(160 * 1024));
    let mut rt = if let Some(rt) = take_vm() {
        rt
    } else {
        let mut config = RuntimeConfig::low_memory();
        config.options.heap.max_bytes = 4 * 1024 * 1024;
        config.options.native_stack_budget = 128 * 1024;
        let mut rt = Box::new(Runtime::with_config(config).map_err(|_| -12)?);
        // With feature "oracle", mode 2 routes run_at to the bytecode loop.
        // Mode 3 only disables native optimizations and still runs JIT code.
        rt.backend_mode(2);
        // Installing hooks also seeds Math.random. Do it once per realm.
        rt.set_host(Box::new(Budget { last_yield: now() }));
        rt
    };
    let script =
        publish_script(&mut rt, src, "el0.js", DebugInfoMode::StripSource).map_err(|_| INVALID)?;
    let start = now();
    START.store(start, Ordering::Relaxed);
    let result = rt.run_script(script);
    if now().wrapping_sub(start) >= BUDGET_US {
        return Err(TIMEOUT);
    }
    let value = result.map_err(|_| INVALID)?.as_f64().ok_or(INVALID)?;
    let integer = value as i32;
    if value != f64::from(integer) {
        return Err(INVALID);
    }
    // Publish only after success. Early returns drop even an interrupted VM.
    VM.store(Box::into_raw(rt), Ordering::Relaxed);
    Ok(integer)
}

/// Discard all globals at navigation. The app's exit reclaims the entire
/// address space even when an explicit reset is skipped.
#[unsafe(no_mangle)]
pub extern "C" fn cz_oxide_eval_reset() -> i32 {
    if RUNNING.swap(true, Ordering::Acquire) {
        return -16;
    }
    drop(take_vm());
    RUNNING.store(false, Ordering::Release);
    0
}

/// Both pointers are in the app's own address space. Leave out untouched
/// on failure. A fault while reading or writing belongs to this process.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn cz_oxide_eval(src: *const u8, len: usize, out: *mut i32) -> i32 {
    if src.is_null() || out.is_null() || !out.is_aligned() || len == 0 || len > 65536 {
        return INVALID;
    }
    if RUNNING.swap(true, Ordering::Acquire) {
        return -16;
    }
    let result = eval(unsafe { core::slice::from_raw_parts(src, len) });
    RUNNING.store(false, Ordering::Release);
    match result {
        Ok(value) => {
            unsafe { out.write(value) };
            0
        }
        Err(rc) => rc,
    }
}
