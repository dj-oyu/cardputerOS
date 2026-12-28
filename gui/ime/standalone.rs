#![no_std]
extern crate alloc;
mod ime;
use core::alloc::{GlobalAlloc, Layout};
extern "C" {
    fn cz_memalign(align: usize, size: usize) -> *mut u8;
    fn cz_free(p: *mut u8);
    fn cz_panic(msg: *const core::ffi::c_char, ...) -> !;
}
struct Heap;
unsafe impl GlobalAlloc for Heap {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        cz_memalign(l.align().max(32), l.size())
    }
    unsafe fn dealloc(&self, p: *mut u8, _: Layout) {
        cz_free(p)
    }
}
#[global_allocator]
static HEAP: Heap = Heap;
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    unsafe { cz_panic(c"SKK".as_ptr()) }
}
