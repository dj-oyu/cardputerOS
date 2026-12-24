#![no_std]

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    extern "C" {
        fn cz_panic(fmt: *const u8, ...) -> !;
    }
    unsafe { cz_panic(b"node byte operations\0".as_ptr()) }
}

mod search;
mod http_head;

// The caller pins the view, including across scheduler yields. Revisit
// an incomplete trailing sequence with the next block (at most 3 bytes).
#[no_mangle]
pub unsafe extern "C" fn cz_node_valid_text(src: *const u8, len: usize, ascii: bool) -> bool {
    extern "C" {
        fn cz_yield();
    }
    let mut bytes = core::slice::from_raw_parts(src, len);
    while !bytes.is_empty() {
        let mut n = bytes.len().min(32768);
        if ascii {
            if !bytes[..n].is_ascii() {
                return false;
            }
        } else if let Err(err) = core::str::from_utf8(&bytes[..n]) {
            if err.error_len().is_some() || n == bytes.len() {
                return false;
            }
            n = err.valid_up_to();
        }
        bytes = &bytes[n..];
        if !bytes.is_empty() {
            cz_yield();
        }
    }
    true
}

// Same invalid-subsequence boundaries as String::from_utf8_lossy, but write
// straight into QuickJS's wide string. Only used on the malformed-input path.
// Safety: src is readable for len bytes. dst is disjoint, aligned and writable
// for len UTF-16 units (each output unit consumes at least one input byte).
#[no_mangle]
pub unsafe extern "C" fn cz_utf8_lossy(dst: *mut u16, src: *const u8, len: usize) -> usize {
    let mut n = 0;
    for chunk in core::slice::from_raw_parts(src, len).utf8_chunks() {
        for unit in chunk.valid().encode_utf16() {
            dst.add(n).write(unit);
            n += 1;
        }
        if !chunk.invalid().is_empty() {
            dst.add(n).write(0xfffd);
            n += 1;
        }
    }
    n
}
