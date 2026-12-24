//! Checks and previews take turns using the compiler. Results carry a Rope snapshot and
//! cursor position so late completions cannot overwrite newer edits.
use super::*;
use crate::save::Slot;
use alloc::{ffi::CString, sync::Arc};
use core::{
    ffi::{c_char, c_void, CStr},
    ops::Range,
};

extern "C" {
    pub(super) fn cz_zcode_check_async(job: *mut c_void) -> i32;
    fn cz_zcode_check_close();
    #[cfg(czc)]
    fn cz_czc_query(src: *const u8, len: usize, msg: *mut u8, cap: usize,
                    kind: *const c_char, pos: u32, path: *const c_char) -> bool;
    fn cz_ts_query(
        src: *const u8,
        len: usize,
        msg: *mut u8,
        cap: usize,
        kind: *const c_char,
        pos: u32,
        query: *const c_char,
        path: *const c_char,
    ) -> i32;
}

#[derive(Clone, Copy, PartialEq)]
pub(super) enum Action {
    #[cfg(inlays)]
    Inlays,
    Check,
    Hover,
    Definition,
    References,
    Symbols,
    Complete,
    Auto,
}

impl Action {
    fn name(self) -> &'static CStr {
        match self {
            #[cfg(inlays)]
            Self::Inlays => c"inlays",
            Self::Check => c"check",
            Self::Hover => c"hover",
            Self::Definition => c"definition",
            Self::References => c"references",
            Self::Symbols => c"symbols",
            Self::Complete | Self::Auto => c"complete",
        }
    }
}

struct Item {
    external: Option<(String, [u32; 2])>,
    span: Range<usize>,
    text: String,
}

struct Report {
    #[cfg(inlays)]
    hints: Vec<inlay::Hint>,
    cached: bool,
    action: Action,
    version: Rope,
    at: usize,
    items: Vec<Item>,
    error: String,
}

struct Job {
    report: Report,
    query: CString,
    path: CString,
    done: Arc<Slot<Report>>,
}

#[derive(Default)]
pub(super) struct Checker {
    path: String,
    done: Arc<Slot<Report>>,
    pending: Option<Action>,
    diagnostics: Option<Report>,
    selected: usize,
    notice: String,
    retry: bool,
}

impl Drop for Checker {
    fn drop(&mut self) {
        unsafe { cz_zcode_check_close() }
    }
}

fn jump(doc: &mut Doc, item: &Item) {
    doc.at = item.span.start;
    doc.anchor = None;
}

fn navigate(e: &mut Editor, file: &mut storage::File, item: &Item) -> &'static str {
    let Some((leaf, pos)) = &item.external else {
        jump(&mut e.doc, item);
        return "";
    };
    if file.busy() || !e.doc.text.is_instance(&e.saved) {
        return "Save changes first (Ctrl+S)";
    }
    if !is_ts(leaf) || leaf.contains(['/', '\\', ':']) {
        return "Invalid destination";
    }
    let Some((dir, _)) = file.path.rsplit_once('/') else {
        return "No folder";
    };
    let Ok(mut next) = storage::open(&alloc::format!("{dir}/{leaf}"), false) else {
        return "Cannot open definition";
    };
    let Some(span) = document::ts_range(&next.editor.doc.text, *pos) else {
        return "Target changed";
    };
    next.editor.doc.at = span.start;
    next.editor.clipboard = core::mem::take(&mut e.clipboard);
    *e = next.editor;
    *file = next.file;
    ""
}

impl Checker {
    pub fn sync(&mut self, path: &str) {
        if self.path != path {
            self.path = String::from(path);
            self.pending = None;
            self.diagnostics = None;
            self.notice.clear();
            self.done = Arc::default();
            self.retry = false;
        }
    }
    pub fn start(&mut self, doc: &Doc, action: Action) -> &'static str {
        if self.pending.is_some() {
            return if action == Action::Auto {
                ""
            } else {
                "TypeScript busy"
            };
        }
        let query = if action == Action::Symbols {
            let Some(q) = storage::prompt(c"Symbols", c"Name or part of name") else {
                return "";
            };
            q
        } else {
            String::new()
        };
        self.notice.clear();
        let job = Box::new(Job {
            report: Report {
                #[cfg(inlays)]
                hints: Vec::new(),
                cached: false,
                action,
                version: doc.text.clone(),
                at: doc.at,
                items: Vec::new(),
                error: String::new(),
            },
            query: CString::new(query).unwrap(),
            path: CString::new(self.path.as_str()).unwrap(),
            done: self.done.clone(),
        });
        let ptr = Box::into_raw(job);
        if unsafe { cz_zcode_check_async(ptr.cast()) } != 0 {
            unsafe { drop(Box::from_raw(ptr)) };
            return if action == Action::Auto {
                ""
            } else {
                "TypeScript busy"
            };
        }
        self.pending = Some(action);
        ""
    }

    pub fn next(&mut self, doc: &mut Doc, backwards: bool) -> &'static str {
        let Some(report) = &self.diagnostics else {
            return "Ctrl+Enter to check";
        };
        if report.items.is_empty() {
            return "No errors";
        }
        self.selected = if backwards {
            report
                .items
                .iter()
                .rposition(|i| i.span.start < doc.at)
                .unwrap_or(report.items.len() - 1)
        } else {
            report
                .items
                .iter()
                .position(|i| i.span.start > doc.at)
                .unwrap_or(0)
        };
        jump(doc, &report.items[self.selected]);
        self.notice.clear();
        ""
    }

    pub fn poll(&mut self, e: &mut Editor, file: &mut storage::File, frame: &mut layout::Frame) {
        let popup = &mut frame.popup;
        if self
            .diagnostics
            .as_ref()
            .is_some_and(|r| !r.version.is_instance(&e.doc.text))
        {
            self.diagnostics = None;
        }
        if self.pending.is_none() {
            return;
        }
        let Some(report) = self.done.swap(None) else {
            return;
        };
        self.pending = None;
        let action = report.action;
        #[cfg(inlays)]
        if action == Action::Inlays {
            if report.version.is_instance(&e.doc.text) {
                frame.hints.accept(report.hints);
            }
            if core::mem::take(&mut self.retry) && !e.ime.pending() {
                self.start(&e.doc, Action::Auto);
            }
            return;
        }
        let valid = report.version.is_instance(&e.doc.text)
            && (action == Action::Check || report.at == e.doc.at);
        if !valid {
            if self.retry && !e.ime.pending() {
                self.start(&e.doc, Action::Auto);
            }
            self.retry = false;
            return;
        }
        self.retry = false;
        if !report.error.is_empty() {
            if action != Action::Auto {
                self.notice = report.error;
            }
            return;
        }
        let items = &report.items;
        if action == Action::Check {
            self.selected = 0;
            self.diagnostics = Some(report);
            return;
        }
        if items.is_empty() {
            if action != Action::Auto {
                self.notice = String::from("No matches");
            }
            return;
        }
        if action == Action::Definition {
            self.notice = String::from(navigate(e, file, &items[0]));
            if report.cached && self.notice.is_empty() {
                self.notice = String::from("Definition / CZC");
            }
            if self.path != file.path {
                self.sync(&file.path);
            }
        } else {
            popup.cached = report.cached;
            popup.action = Some(action);
            popup.items = report.items;
            popup.index = 0;
        }
    }

    pub fn typing(&mut self, doc: &Doc, ch: char, completing: bool) {
        if ch == '.'
            || ((completing || matches!(self.pending, Some(Action::Auto | Action::Complete)))
                && (ch.is_alphanumeric() || matches!(ch, '_' | '$')))
        {
            if self.pending.is_some() {
                self.retry = true;
            } else {
                self.start(doc, Action::Auto);
            }
        }
    }

    pub fn key(&mut self) {
        self.notice.clear();
        self.retry = false;
    }

    pub fn status(&self, span: &mut Option<Range<usize>>) -> &str {
        if !self.notice.is_empty() {
            return &self.notice;
        }
        #[cfg(inlays)]
        if self.pending == Some(Action::Inlays) { return ""; }
        if let Some(action) = self.pending {
            return if action == Action::Check {
                "Checking TypeScript..."
            } else {
                "TypeScript..."
            };
        }
        if let Some(report) = &self.diagnostics {
            if let Some(item) = report.items.get(self.selected) {
                *span = Some(item.span.clone());
                return &item.text;
            }
            return "TypeScript OK";
        }
        ""
    }
}

#[derive(Default)]
pub(super) struct Popup {
    cached: bool,
    action: Option<Action>,
    items: Vec<Item>,
    index: usize,
}

impl Popup {
    pub fn open(&self) -> bool {
        !self.items.is_empty()
    }

    pub fn completing(&self) -> bool {
        self.open() && matches!(self.action, Some(Action::Complete | Action::Auto))
    }
    pub fn hint(&self) -> &'static str {
        if self.completing() {
            "Enter Accept  Esc Cancel"
        } else if self.action == Some(Action::Hover) {
            "Enter / Esc Close"
        } else {
            "Enter Jump  Esc Cancel"
        }
    }

    pub fn key(
        &mut self,
        key: i32,
        e: &mut Editor,
        file: &mut storage::File,
    ) -> Option<&'static str> {
        if !self.open() {
            return None;
        }
        let n = self.items.len();
        match key {
            -9 => self.index = (self.index + n - 1) % n,
            -10 => self.index = (self.index + 1) % n,
            10 => {
                let item = &self.items[self.index];
                if !self.completing() {
                    let msg = if self.action == Some(Action::Hover) {
                        ""
                    } else {
                        navigate(e, file, item)
                    };
                    self.items.clear();
                    return Some(msg);
                }
                let ok = e.replace(
                    item.span.start,
                    item.span.end,
                    &item.text,
                    item.span.start + item.text.len(),
                );
                self.items.clear();
                if !ok {
                    return Some("1 MiB limit");
                }
            }
            -8 => self.items.clear(),
            _ => {
                self.items.clear();
                return None;
            }
        }
        Some("")
    }

    pub fn draw(&self, ui: &widgets::Ui, (cx, cy): (i32, i32), counter: &mut String) {
        if !self.open() {
            return;
        }
        let hover = self.action == Some(Action::Hover);
        let title = match self.action {
            Some(Action::Hover) if self.cached => "TYPE INFO / CZC",
            Some(Action::Hover) => "TYPE INFO",
            Some(Action::References) => "REFERENCES",
            Some(Action::Symbols) => "SYMBOLS",
            _ => "COMPLETION",
        };
        let start = self
            .index
            .saturating_sub(2)
            .min(self.items.len().saturating_sub(4));
        let page = &self.items[start..self.items.len().min(start + 4)];
        let w = if self.completing() {
            page.iter()
                .map(|item| width(&item.text) + 24)
                .max()
                .unwrap_or(0)
                .clamp(148, 308)
        } else {
            308
        };
        let x = (cx - 6).clamp(6, 314 - w);
        let mut lines = [""; 5];
        let count = if hover {
            let mut s = self.items[0].text.as_str();
            let mut n = 0;
            while !s.is_empty() && n < lines.len() {
                let mut end = fitted(s, w - 22);
                if end < s.len() {
                    if let Some(space) = s[..end].rfind(' ') {
                        end = space;
                    }
                }
                lines[n] = &s[..end];
                s = s[end..].trim_start();
                n += 1;
            }
            n
        } else {
            page.len()
        };
        let h = 20 + 17 * count as i32;
        let y = if cy + 18 + h <= 155 {
            cy + 18
        } else {
            (cy - h - 2).max(14)
        };
        counter.clear();
        if !hover {
            let _ = write!(counter, "{}/{}", self.index + 1, self.items.len());
        }
        ui.panel(x, y, w, h, title, counter);
        for i in 0..count {
            let row = y + 15 + i as i32 * 17;
            let bg = if !hover && start + i == self.index {
                ui.rounded(x + 4, row, w - 8, 17, 3, BAR);
                BAR
            } else {
                ACTIVE
            };
            let s = if hover {
                lines[i]
            } else {
                page[i].text.as_str()
            };
            let end = fitted(s, w - 22);
            text(x + 9, row, &s[..end], 0xffff, bg, false);
        }
    }
}

fn fitted(s: &str, max: i32) -> usize {
    let mut used = 0;
    for (i, ch) in s.char_indices() {
        used += width(ch.encode_utf8(&mut [0; 4]));
        if used > max {
            return i;
        }
    }
    s.len()
}

#[no_mangle]
unsafe extern "C" fn cz_zcode_check(ptr: *mut c_void) {
    let mut job = Box::from_raw(ptr.cast::<Job>());
    let report = &mut job.report;
    let text = &report.version;
    let src = String::from(text.slice(..));
    #[cfg(inlays)]
    if report.action == Action::Inlays {
        report.hints = inlay::read(text, &src, &job.path);
        job.done.swap(Some(job.report));
        return;
    }
    let pos = text.char_to_utf16_cu(text.byte_to_char(report.at));
    let mut buf = vec![0u8; 65536];
    #[cfg(czc)]
    if matches!(report.action, Action::Hover | Action::Definition) {
        report.cached = cz_czc_query(src.as_ptr(), src.len(), buf.as_mut_ptr(), buf.len(),
                                     report.action.name().as_ptr(), pos as u32, job.path.as_ptr());
    }
    let rc = if report.cached {
        0
    } else {
        cz_ts_query(
            src.as_ptr(),
            src.len(),
            buf.as_mut_ptr(),
            buf.len(),
            report.action.name().as_ptr(),
            pos as u32,
            job.query.as_ptr(),
            job.path.as_ptr(),
        )
    };
    let n = buf.iter().position(|&b| b == 0).unwrap_or(buf.len());
    let data = String::from_utf8_lossy(&buf[..n]);
    if rc != 0 {
        report.error = data.into_owned();
    } else {
        for row in data.lines() {
            let mut fields = row.splitn(4, '\t');
            let Some(start) = fields.next().and_then(|s| s.parse::<u32>().ok()) else {
                continue;
            };
            let Some(length) = fields.next().and_then(|s| s.parse::<u32>().ok()) else {
                continue;
            };
            let Some(label) = fields.next() else { continue };
            let (span, external) = if let Some(file) = fields.next() {
                if !matches!(
                    report.action,
                    Action::Definition | Action::References | Action::Symbols
                ) {
                    continue;
                }
                (0..0, Some((String::from(file), [start, length])))
            } else {
                let Some(span) = document::ts_range(text, [start, length]) else {
                    continue;
                };
                (span, None)
            };
            report.items.push(Item {
                span,
                external,
                text: String::from(label),
            });
        }
    }
    job.done.swap(Some(job.report));
}
