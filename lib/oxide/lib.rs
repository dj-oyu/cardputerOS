#![no_std]
use core::alloc::{GlobalAlloc, Layout};
use oxide_core::{Runtime, RuntimeConfig};
unsafe extern "C" {
    fn take(n: usize) -> *mut u8;
    fn give(p: *mut u8);

    fn panic_report();
}
struct A;
unsafe impl GlobalAlloc for A {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        if l.align() > 16 {
            return core::ptr::null_mut();
        }
        unsafe { take(l.size()) }
    }
    unsafe fn dealloc(&self, p: *mut u8, _: Layout) {
        unsafe { give(p) }
    }
}
#[global_allocator]
static ALLOC: A = A;
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    unsafe { panic_report() };
    loop {
        core::hint::spin_loop()
    }
}

extern crate alloc;

#[cfg(not(feature = "zclaw"))]
mod engine;
#[cfg(feature = "zclaw")]
mod actions;
