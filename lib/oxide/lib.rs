#![no_std]
use core::alloc::{GlobalAlloc, Layout};
use oxide_core::{Runtime, RuntimeConfig};
unsafe extern "C" {
    #[cfg_attr(feature = "el0", link_name = "cz_free")]
    fn give(p: *mut u8);
    #[cfg(not(feature = "el0"))]
    fn oxide_take(n: usize) -> *mut u8;
    #[cfg(not(feature = "el0"))]
    fn oxide_give(p: *mut u8, n: usize);
    #[cfg(not(feature = "el0"))]
    fn oxide_grow(p: *mut u8, old: usize, size: usize) -> *mut u8;
    #[cfg(feature = "el0")]
    fn cz_malloc(n: usize) -> *mut u8;
    #[cfg(feature = "el0")]
    fn cz_realloc(p: *mut u8, size: usize) -> *mut u8;

    #[cfg(not(feature = "el0"))]
    fn panic_report();
    #[cfg(feature = "el0")]
    fn cz_panic(format: *const core::ffi::c_char, ...) -> !;
}
// An ELF app has the heap of its process, without the counting of the kernel's.
#[cfg(feature = "el0")]
unsafe fn oxide_take(n: usize) -> *mut u8 {
    unsafe { cz_malloc(n) }
}
#[cfg(feature = "el0")]
unsafe fn oxide_give(p: *mut u8, _: usize) {
    unsafe { give(p) }
}
#[cfg(feature = "el0")]
unsafe fn oxide_grow(p: *mut u8, _: usize, size: usize) -> *mut u8 {
    unsafe { cz_realloc(p, size) }
}
struct A;
unsafe impl GlobalAlloc for A {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        if l.align() > 16 {
            return core::ptr::null_mut();
        }
        unsafe { oxide_take(l.size()) }
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, size: usize) -> *mut u8 {
        // Only allocations with alignment <= 16 reach here. The main heap
        // preserves that alignment even when it has to move the block.
        unsafe { oxide_grow(p, l.size(), size) }
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        unsafe { oxide_give(p, l.size()) }
    }
}
#[global_allocator]
static ALLOC: A = A;
#[panic_handler]
#[cfg(not(feature = "el0"))]
fn panic(_: &core::panic::PanicInfo) -> ! {
    unsafe { panic_report() };
    loop {
        core::hint::spin_loop()
    }
}
#[cfg(feature = "el0")]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    // libcz terminates only this process, including on allocator failure.
    unsafe { cz_panic(c"Oxide EL0 panic".as_ptr()) }
}

extern crate alloc;

/// What runs a VM has at least 1 MiB of stack: OXIDE_STACK in shell.c, the jsapp
/// processes of lib/node/view.c, OW_STACK in workers.h and WEB_SIDE_STACK in
/// lib/web/beside.h. The parser may use the first 512 KiB.
#[cfg(any(feature = "shell", not(any(feature = "zclaw", feature = "el0"))))]
const PARSER_STACK: usize = 512 * 1024;
/// Stack that nested calls from Rust into JavaScript may use before they throw
/// (the engine's default is the whole 1 MiB). Keep it below PARSER_STACK: a
/// compile that starts under the parser's floor ignores the floor and assumes
/// another 1 MiB. The rest is for the natives called at the limit.
#[cfg(any(feature = "shell", not(any(feature = "zclaw", feature = "el0"))))]
const NATIVE_STACK: usize = 448 * 1024;

#[cfg(all(feature = "el0", any(feature = "shell", feature = "zclaw")))]
compile_error!("Build the EL0 library separately from the kernel shell");
#[cfg(feature = "el0")]
mod el0;
#[cfg(not(any(feature = "shell", feature = "zclaw", feature = "el0")))]
mod engine;
#[cfg(feature = "shell")]
mod shell;
#[cfg(feature = "web")]
mod page;
#[cfg(feature = "web")]
mod page_gl;
#[cfg(feature = "zclaw")]
mod actions;
