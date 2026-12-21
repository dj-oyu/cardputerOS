use super::*;
use core::ffi::c_char;

extern "C" {
    fn cz_open(path: *const c_char, flags: i32, file: *mut *mut core::ffi::c_void) -> i32;
    fn cz_close(file: *mut core::ffi::c_void) -> i32;
    fn cz_fsize(file: *mut core::ffi::c_void) -> i64;
    fn cz_seek(file: *mut core::ffi::c_void, offset: i64, whence: i32) -> i64;
    fn cz_read(file: *mut core::ffi::c_void, p: *mut u8, len: usize) -> isize;
}

pub(crate) fn lookup(key: &str) -> Result<Vec<String>, &'static str> {
    let mut file = core::ptr::null_mut();
    if unsafe { cz_open(c"/sd/zcode.skk".as_ptr(), 0, &mut file) } != 0 {
        return Err("No zcode.skk   Enter keeps kana");
    }
    let n = unsafe { cz_fsize(file) };
    let result = if n <= 0 || n % 4096 != 0 || n > 64 * 1024 * 1024 {
        Err("Invalid zcode.skk")
    } else {
        search(key, n as usize / 4096, |page, buf| unsafe {
            let off = (page * 4096) as i64;
            cz_seek(file, off, 0) == off
                && cz_read(file, buf.as_mut_ptr(), buf.len()) == buf.len() as isize
        })
    };
    unsafe {
        cz_close(file);
    }
    result
}
