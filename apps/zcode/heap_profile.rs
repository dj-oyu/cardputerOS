//! QEMU-only counters for Rust payload bytes, excluding allocator metadata.
use super::*;
use core::{
    ffi::{c_char, CStr},
    sync::atomic::{AtomicUsize, Ordering::Relaxed},
};

static LIVE: AtomicUsize = AtomicUsize::new(0);
static HIGH: AtomicUsize = AtomicUsize::new(0);
static ALLOCS: AtomicUsize = AtomicUsize::new(0);
static FREES: AtomicUsize = AtomicUsize::new(0);

pub(super) fn allocated(size: usize) {
    ALLOCS.fetch_add(1, Relaxed);
    let live = LIVE.fetch_add(size, Relaxed) + size;
    HIGH.fetch_max(live, Relaxed);
}
pub(super) fn freed(size: usize) {
    FREES.fetch_add(1, Relaxed);
    LIVE.fetch_sub(size, Relaxed);
}

// Use non-overlapping scopes in the benchmark. Includes any concurrent
// editor activity while a scope is running.
pub(super) struct Scope(&'static CStr, usize, usize, usize, u64);
pub(super) fn measure(label: &'static CStr) -> Scope {
    let base = LIVE.load(Relaxed);
    HIGH.store(base, Relaxed);
    Scope(
        label,
        base,
        ALLOCS.load(Relaxed),
        FREES.load(Relaxed),
        unsafe { cz_time_us() },
    )
}
impl Drop for Scope {
    fn drop(&mut self) {
        extern "C" {
            fn cz_log(level: i32, tag: *const c_char, fmt: *const c_char, ...);
        }
        unsafe {
            cz_log(
                2,
                c"zcode".as_ptr(),
                c"heap %s alloc=%u free=%u peak_delta=%u live_delta=%d us=%u".as_ptr(),
                self.0.as_ptr(),
                (ALLOCS.load(Relaxed) - self.2) as u32,
                (FREES.load(Relaxed) - self.3) as u32,
                HIGH.load(Relaxed).saturating_sub(self.1) as u32,
                LIVE.load(Relaxed).wrapping_sub(self.1) as i32,
                (cz_time_us() - self.4) as u32,
            );
        }
    }
}

pub(super) fn redraws() {
    let mut e = Editor::new(SAMPLE, false);
    e.source = true;
    let mut frame = layout::Frame::default();
    {
        let _scope = measure(c"cold");
        draw(&mut e, "/sd/zcode.md", "", &mut frame);
    }
    let _scope = measure(c"redraw32");
    for _ in 0..32 {
        draw(&mut e, "/sd/zcode.md", "", &mut frame);
    }
}
