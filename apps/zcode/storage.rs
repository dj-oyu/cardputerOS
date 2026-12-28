use super::*;
use crate::document::{new_path, Encoding};
use crate::save::{Mailbox, Request};
use alloc::{ffi::CString, sync::Arc};
use core::ffi::{c_char, c_void, CStr};

extern "C" {
    fn cz_zcode_submit(request: *mut core::ffi::c_void) -> i32;
    #[cfg(slow_save)]
    fn cz_sleep_ms(ms: u32);
    fn cz_close(file: *mut core::ffi::c_void) -> i32;
    fn cz_read(file: *mut core::ffi::c_void, p: *mut u8, len: usize) -> isize;
    fn cz_stage_write(stage: *mut c_void, p: *const u8, len: usize) -> i32;
    fn cz_write(file: *mut c_void, p: *const u8, len: usize) -> isize;
    fn cz_zcode_source(path: *const c_char, out: *mut *mut c_void, limit: usize) -> i32;
    fn cz_zcode_save(path: *const c_char, context: *mut c_void, create: i32) -> i32;
    fn cz_zcode_pick(out: *mut u8, cap: usize, worktrees: bool) -> i32;
    fn cz_ui_input(
        title: *const c_char,
        prompt: *const c_char,
        buf: *mut u8,
        size: usize,
        password: bool,
    ) -> i32;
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

pub(super) fn pick(worktrees: bool) -> Result<Option<Draft>, &'static str> {
    let mut bytes = [0u8; 512];
    match unsafe { cz_zcode_pick(bytes.as_mut_ptr(), bytes.len(), worktrees) } {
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

const CHUNK: usize = 32 * 1024;
fn source<T>(
    path: &CStr,
    consume: impl FnOnce(*mut c_void, usize) -> Result<T, &'static str>,
) -> Result<Option<T>, &'static str> {
    let mut file = core::ptr::null_mut();
    match unsafe { cz_zcode_source(path.as_ptr(), &mut file, LIMIT) } {
        -1 => Ok(None),
        n if n >= 0 => {
            let result = consume(file, n as usize);
            if unsafe { cz_close(file) } != 0 {
                return Err("Read failed");
            }
            result.map(Some)
        }
        _ => Err("Check SD, backups or 1 MiB limit"),
    }
}
fn read(file: *mut c_void, part: &mut [u8]) -> bool {
    unsafe { cz_read(file, part.as_mut_ptr(), part.len()) == part.len() as isize }
}

#[derive(Default)]
pub(super) struct File {
    pub(super) path: String,
    exists: bool,
    pending: Option<Arc<Mailbox>>,
}

pub(super) fn open(path: &str, sample: bool) -> Result<Draft, &'static str> {
    #[cfg(heap_profile)]
    let _scope = heap_profile::measure(c"open");
    let name = CString::new(path).map_err(|_| "Invalid path")?;
    let original = source(&name, |file, size| {
        let mut buf = vec![0; size.clamp(4, CHUNK)];
        Encoding::read(size, &mut buf, |part| read(file, part))
    })?;
    let exists = original.is_some();
    let editor = match original {
        Some((format, text)) => {
            let mut editor = Editor::from_rope(text, 0);
            editor.format = format;
            editor
        }
        None if sample => Editor::new(SAMPLE, true),
        None => return Err("File not found"),
    };
    Ok(Draft {
        editor,
        file: File {
            path: path.into(),
            exists,
            pending: None,
        },
    })
}

fn verify(file: *mut c_void, size: usize, format: Encoding, expected: &Rope,
          buffer: &mut [u8]) -> Result<(), &'static str> {
    if format.size(expected) != size {
        return Err("File changed on disk");
    }
    let mut bytes = format.encoded(expected);
    let mut remaining = size;
    while remaining != 0 {
        let n = remaining.min(buffer.len());
        let part = &mut buffer[..n];
        if !read(file, part) {
            return Err("Read failed");
        }
        if !bytes.by_ref().take(n).eq(part.iter().copied()) {
            return Err("File changed on disk");
        }
        remaining -= n;
        if remaining != 0 {
            unsafe { cz_yield() }
        }
    }
    Ok(())
}

#[cfg(czgitfs)]
#[no_mangle]
pub extern "C" fn cz_zcode_matches(editor: *const c_void, path: *const c_char) -> bool {
    // Both are borrowed during the modal action. A changed file must be reopened.
    let editor = unsafe { &*editor.cast::<Editor>() };
    let path = unsafe { CStr::from_ptr(path) };
    matches!(source(path, |file, size| {
        let mut buf = vec![0; size.clamp(1, CHUNK)];
        verify(file, size, editor.format, &editor.saved, &mut buf)
    }), Ok(Some(())))
}

#[cfg(czgitfs)]
pub(super) fn git(editor: &Editor, path: &str) -> Option<&'static str> {
    extern "C" {
        fn cz_zcode_git(editor: *const c_void, path: *const c_char) -> i32;
    }
    let Ok(name) = CString::new(path) else { return Some("Invalid path") };
    Some(match unsafe { cz_zcode_git(core::ptr::from_ref(editor).cast(), name.as_ptr()) } {
        0 => "",
        1 => "Staged",
        2 => "Unstaged",
        3 => "Committed",
        -2 => "File changed - reopen it",
        -3 => return None,
        _ => "Check worktree and retry",
    })
}

fn write(req: &Request) -> Result<(), &'static str> {
    #[cfg(heap_profile)]
    let _scope = heap_profile::measure(c"write");
    #[cfg(slow_save)]
    unsafe {
        cz_sleep_ms(1500);
    }
    let path = CString::new(req.path.as_str()).map_err(|_| "Invalid path")?;
    let old_size = req.expected.as_ref().map_or(0, |r| req.format.size(r));
    let capacity = old_size.max(req.format.size(&req.snapshot)).clamp(1, CHUNK);
    let mut buffer = vec![0; capacity];
    let exists = source(&path, |file, size| {
        if req.save_as {
            return Err("Name already exists");
        }
        let expected = req.expected.as_ref().ok_or("File changed on disk")?;
        verify(file, size, req.format, expected, &mut buffer)
    })?
    .is_some();
    if exists != req.expected.is_some() {
        return Err("File changed on disk");
    }
    let mut output = Output {
        req,
        buffer: &mut buffer,
    };
    if unsafe {
        cz_zcode_save(
            path.as_ptr(),
            core::ptr::from_mut(&mut output).cast(),
            (!exists) as i32,
        )
    } != 0
    {
        return Err("Save failed - check SD");
    }
    Ok(())
}

struct Output<'a> {
    req: &'a Request,
    buffer: &'a mut [u8],
}

#[no_mangle]
pub extern "C" fn cz_zcode_stream(context: *mut c_void, file: *mut c_void, staged: bool) -> i32 {
    // write_new calls back synchronously and never retains the pointer.
    let output = unsafe { &mut *context.cast::<Output<'_>>() };
    let req = output.req;
    let result = req
        .format
        .stream(&req.snapshot, output.buffer, |part| unsafe {
            if staged {
                cz_stage_write(file, part.as_ptr(), part.len()) == 0
            } else {
                cz_write(file, part.as_ptr(), part.len()) == part.len() as isize
            }
        });
    if result.is_ok() {
        0
    } else {
        -1
    }
}

#[no_mangle]
pub extern "C" fn cz_zcode_write(raw: *mut core::ffi::c_void) {
    // The successful submit transfers exactly one owned request.
    let task = unsafe { Box::from_raw(raw.cast::<Request>()) };
    task.run(write);
}

impl File {
    pub(super) fn busy(&self) -> bool {
        self.pending.is_some()
    }

    pub(super) fn finish(&mut self, editor: &mut Editor) -> Option<&'static str> {
        let report = self.pending.as_ref()?.completion()?;
        self.pending = None;
        if let Some(saved) = report.saved {
            self.path = report.path;
            self.exists = true;
            editor.saved = saved;
        }
        Some(report.error.unwrap_or_else(|| {
            if editor.saved.is_instance(&editor.doc.text) {
                "Saved"
            } else {
                "Saved - newer edits unsaved"
            }
        }))
    }

    pub(super) fn save(
        &mut self,
        editor: &Editor,
        save_as: bool,
    ) -> Result<&'static str, &'static str> {
        if let Some(mail) = &self.pending {
            if save_as {
                return Err("Wait for save to finish");
            }
            mail.queue(editor.doc.text.clone());
            return Ok("Save queued");
        }
        let choose = save_as || self.path.is_empty();
        let path = if choose {
            let label = if cfg!(czgitfs) { c"SD name or /wt/tree/file" } else { c"/sd .md .c .js .mjs .ts .tsx .jsx" };
            let Some(input) = prompt(c"Save As", label) else {
                return Ok("");
            };
            new_path(&input)?
        } else {
            self.path.clone()
        };
        let mail = Arc::new(Mailbox::default());
        let request = Box::new(Request {
            path,
            format: editor.format,
            save_as: choose,
            expected: (!choose && self.exists).then(|| editor.saved.clone()),
            snapshot: editor.doc.text.clone(),
            mail: mail.clone(),
        });
        let ptr = Box::into_raw(request);
        if unsafe { cz_zcode_submit(ptr.cast()) } != 0 {
            unsafe {
                drop(Box::from_raw(ptr));
            }
            return Err("Cannot start save");
        }
        self.pending = Some(mail);
        Ok("Saving...")
    }
}
