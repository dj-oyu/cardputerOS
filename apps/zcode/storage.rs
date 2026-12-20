use super::*;
use crate::document::{new_path, Encoding};
use alloc::ffi::CString;
use core::ffi::{c_char, CStr};

extern "C" {
    fn cz_open(path: *const c_char, flags: i32, file: *mut *mut core::ffi::c_void) -> i32;
    fn cz_close(file: *mut core::ffi::c_void) -> i32;
    fn cz_fsize(file: *mut core::ffi::c_void) -> i64;
    fn cz_seek(file: *mut core::ffi::c_void, offset: i64, whence: i32) -> i64;
    fn cz_read(file: *mut core::ffi::c_void, p: *mut u8, len: usize) -> isize;
    fn cz_zcode_load(path: *const c_char, p: *mut u8, limit: usize) -> i32;
    fn cz_zcode_save(path: *const c_char, p: *const u8, len: usize, create: i32) -> i32;
    fn cz_zcode_pick(out: *mut u8, cap: usize) -> i32;
    fn cz_ui_input(
        title: *const c_char,
        prompt: *const c_char,
        buf: *mut u8,
        size: usize,
        password: bool,
    ) -> i32;
}

pub(super) fn lookup(key: &str) -> Result<Vec<String>, &'static str> {
    let mut file = core::ptr::null_mut();
    if unsafe { cz_open(c"/sd/zcode.skk".as_ptr(), 0, &mut file) } != 0 {
        return Err("No zcode.skk   Enter keeps kana");
    }
    let n = unsafe { cz_fsize(file) };
    let result = if n <= 0 || n % 4096 != 0 || n > 64 * 1024 * 1024 {
        Err("Invalid zcode.skk")
    } else {
        ime::search(key, n as usize / 4096, |page, buf| unsafe {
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

pub(super) fn prompt(title: &CStr, label: &CStr) -> Option<String> {
    let mut bytes = [0; 256];
    let len = unsafe {
        cz_ui_input(
            title.as_ptr(),
            label.as_ptr(),
            bytes.as_mut_ptr(),
            bytes.len(),
            false,
        )
    };
    if len <= 0 {
        return None;
    }
    core::str::from_utf8(&bytes[..len as usize])
        .ok()
        .map(String::from)
}

pub(super) fn pick() -> Result<Option<Draft>, &'static str> {
    let mut bytes = [0u8; 512];
    match unsafe { cz_zcode_pick(bytes.as_mut_ptr(), bytes.len()) } {
        0 => Ok(None),
        1 => {
            let path = CStr::from_bytes_until_nul(&bytes)
                .ok()
                .and_then(|s| s.to_str().ok())
                .ok_or("Invalid path")?;
            open(path, false).map(Some)
        }
        -2 => Err("Too many entries (max 512)"),
        _ => Err("Cannot list directory"),
    }
}

fn read(path: &CStr) -> Result<Option<Vec<u8>>, &'static str> {
    let mut buf = vec![0; LIMIT];
    match unsafe { cz_zcode_load(path.as_ptr(), buf.as_mut_ptr(), buf.len()) } {
        -1 => Ok(None),
        n if n >= 0 => {
            buf.truncate(n as usize);
            Ok(Some(buf))
        }
        _ => Err("Check SD, backups or 16 KiB limit"),
    }
}

#[derive(Default)]
pub(super) struct File {
    pub(super) path: String,
    original: Option<Vec<u8>>,
    format: Encoding,
}

pub(super) fn open(path: &str, sample: bool) -> Result<Draft, &'static str> {
    let original = read(&CString::new(path).map_err(|_| "Invalid path")?)?;
    let (format, text) = match &original {
        Some(bytes) => Encoding::decode(bytes)?,
        None if sample => (Encoding::default(), SAMPLE.into()),
        None => return Err("File not found"),
    };
    Ok(Draft {
        editor: Editor::new(&text, original.is_none()),
        file: File {
            path: path.into(),
            original,
            format,
        },
    })
}

impl File {
    pub(super) fn save(
        &mut self,
        editor: &mut Editor,
        save_as: bool,
    ) -> Result<&'static str, &'static str> {
        let choose = save_as || self.path.is_empty();
        let target = if choose {
            let Some(input) = prompt(c"Save As", c"New name under /sd (.md)") else {
                return Ok("");
            };
            new_path(&input)?
        } else {
            self.path.clone()
        };
        let path = CString::new(target.as_str()).map_err(|_| "Invalid path")?;
        let existing = read(&path)?;
        if choose && existing.is_some() {
            return Err("Name already exists");
        }
        if !choose && existing != self.original {
            return Err("File changed on disk");
        }
        let bytes = self.format.encode(&editor.doc.text)?;
        if unsafe {
            cz_zcode_save(
                path.as_ptr(),
                bytes.as_ptr(),
                bytes.len(),
                existing.is_none() as i32,
            )
        } != 0
        {
            return Err("Save failed - check SD");
        }
        self.path = target;
        self.original = Some(bytes);
        editor.saved = editor.doc.text.clone();
        Ok("Saved")
    }
}
