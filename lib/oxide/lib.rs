#![no_std]
use core::alloc::{GlobalAlloc, Layout};
use oxide_core::{Runtime, RuntimeConfig};
unsafe extern "C" {
    #[cfg_attr(feature = "el0", link_name = "cz_malloc")]
    fn take(n: usize) -> *mut u8;
    #[cfg_attr(feature = "el0", link_name = "cz_free")]
    fn give(p: *mut u8);
    #[cfg_attr(feature = "el0", link_name = "cz_realloc")]
    fn oxide_resize(p: *mut u8, size: usize) -> *mut u8;

    #[cfg(not(feature = "el0"))]
    fn panic_report();
    #[cfg(feature = "el0")]
    fn cz_panic(format: *const core::ffi::c_char, ...) -> !;
}
struct A;
unsafe impl GlobalAlloc for A {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        if l.align() > 16 {
            return core::ptr::null_mut();
        }
        unsafe { take(l.size()) }
    }
    unsafe fn realloc(&self, p: *mut u8, _layout: Layout, size: usize) -> *mut u8 {
        // Only allocations with alignment <= 16 reach here. The main heap
        // preserves that alignment even when it has to move the block.
        unsafe { oxide_resize(p, size) }
    }
    unsafe fn dealloc(&self, p: *mut u8, _: Layout) {
        unsafe { give(p) }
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

#[cfg(all(feature = "el0", any(feature = "shell", feature = "zclaw")))]
compile_error!("Build the EL0 library separately from the kernel shell");
#[cfg(feature = "el0")]
mod el0;
#[cfg(not(any(feature = "shell", feature = "zclaw", feature = "el0")))]
mod engine;
#[cfg(feature = "shell")]
mod shell;
#[cfg(feature = "zclaw")]
mod actions;
