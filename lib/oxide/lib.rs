#![no_std]
use core::alloc::{GlobalAlloc, Layout};
use oxide_core::{Runtime, RuntimeConfig};
unsafe extern "C" {
    fn give(p: *mut u8);
    fn oxide_take(n: usize) -> *mut u8;
    fn oxide_give(p: *mut u8, n: usize);
    fn oxide_grow(p: *mut u8, old: usize, size: usize) -> *mut u8;

    fn panic_report();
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
fn panic(_: &core::panic::PanicInfo) -> ! {
    unsafe { panic_report() };
    loop {
        core::hint::spin_loop()
    }
}

extern crate alloc;

#[cfg(not(any(feature = "shell", feature = "zclaw")))]
mod engine;
#[cfg(feature = "shell")]
mod shell;
#[cfg(feature = "web")]
mod page;
#[cfg(feature = "zclaw")]
mod actions;
