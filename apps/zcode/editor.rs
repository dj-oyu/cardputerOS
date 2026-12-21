#![cfg_attr(not(test), no_std)]

extern crate alloc;
mod document;
#[path = "../../gui/ime/ime.rs"]
mod ime;
mod lines;
mod save;
use alloc::{string::String, vec::Vec};
use ropey::Rope;

fn checkpoint(i: usize) {
    if i % 16 == 15 {
        #[cfg(not(test))]
        unsafe {
            platform::cz_yield()
        }
    }
}

#[cfg(not(test))]
mod platform;

const LIMIT: usize = 1024 * 1024;
const HISTORY_BYTES: usize = 4 * LIMIT;
const SAMPLE: &str = "# 買い物と作業メモ
- [x] 基板を発注する
- [ ] ケースを **3D 印刷** する
- [ ] `zcode` を実機で試す
## メモ
> CMA は **64MB** しかない。
詳細は [development.md](../development.md) を参照
```python
import zero_ui as ui
ui.font(12)
```";

#[derive(Clone, PartialEq, Debug)]
struct Doc {
    text: Rope,
    at: usize,
    anchor: Option<usize>,
}

#[derive(Clone, Copy, PartialEq)]
enum Kind {
    Typing,
    Backspace,
    Delete,
    Other,
}

struct Group {
    alternate: Doc,
    before: (usize, Option<usize>),
    after: usize,
    row: usize,
    reserved: usize,
}

struct Editor {
    doc: Doc,
    saved: Rope,
    fences: lines::Fences,
    group: Kind,
    format: document::Encoding,
    undo: Vec<Group>,
    redo: Vec<Group>,
    source: bool,
    first: usize,
    wrapped: usize,
    clipboard: String,
    ime: ime::Ime,
}

impl Doc {
    fn range(&self) -> core::ops::Range<usize> {
        let a = self.anchor.unwrap_or(self.at);
        a.min(self.at)..a.max(self.at)
    }
    fn start(&self) -> usize {
        self.text.line_to_byte(self.text.byte_to_line(self.at))
    }
    fn end(&self) -> usize {
        self.line_end(self.text.byte_to_line(self.at))
    }
    fn line_end(&self, row: usize) -> usize {
        if row + 1 == self.text.len_lines() {
            self.text.len_bytes()
        } else {
            self.text.line_to_byte(row + 1) - 1
        }
    }
    fn prev(&self) -> usize {
        self.text
            .char_to_byte(self.text.byte_to_char(self.at).saturating_sub(1))
    }
    fn next(&self) -> usize {
        self.text
            .char_to_byte((self.text.byte_to_char(self.at) + 1).min(self.text.len_chars()))
    }
    fn vertical(&mut self, down: bool) {
        let row = self.text.byte_to_line(self.at);
        let col = self.text.byte_to_char(self.at) - self.text.line_to_char(row);
        let next = if down {
            (row + 1).min(self.text.len_lines() - 1)
        } else {
            row.saturating_sub(1)
        };
        let end = self.text.byte_to_char(self.line_end(next));
        self.at = self
            .text
            .char_to_byte((self.text.line_to_char(next) + col).min(end));
    }
}

impl Editor {
    fn new(text: &str, sample: bool) -> Self {
        let at = if sample {
            text.find("- [ ]").unwrap_or(0)
        } else {
            0
        };
        Self::from_rope(Rope::from_str(text), at)
    }

    fn from_rope(text: Rope, at: usize) -> Self {
        Self {
            doc: Doc {
                text: text.clone(),
                at,
                anchor: None,
            },
            saved: text,
            fences: lines::Fences::default(),
            group: Kind::Other,
            format: document::Encoding::default(),
            undo: Vec::new(),
            redo: Vec::new(),
            first: 0,
            wrapped: 0,
            source: false,
            clipboard: String::new(),
            ime: ime::Ime::default(),
        }
    }

    fn replace(&mut self, start: usize, end: usize, value: &str, at: usize) -> bool {
        self.edit(start, end, value, at, Kind::Other)
    }

    fn edit(&mut self, start: usize, end: usize, value: &str, at: usize, kind: Kind) -> bool {
        let text = &self.doc.text;
        let bytes = text.len_bytes() - (end - start) + value.len();
        if bytes > LIMIT || !self.format.fits(bytes, text, start, end, value) {
            return false;
        }
        if start == end && value.is_empty() {
            return true;
        }
        self.record(start, at, kind, (end - start).max(value.len()));
        let text = &mut self.doc.text;
        let a = text.byte_to_char(start);
        if end > start {
            text.remove(a..text.byte_to_char(end));
        }
        if !value.is_empty() {
            text.insert(a, value);
        }
        true
    }

    fn record(&mut self, start: usize, at: usize, kind: Kind, changed: usize) {
        let row = self.doc.text.byte_to_line(start);
        let merge = kind != Kind::Other
            && self.group == kind
            && self.doc.range().is_empty()
            && self.undo.last().is_some_and(|g| g.after == self.doc.at);
        self.redo.clear();
        if !merge {
            self.undo.push(Group {
                alternate: self.doc.clone(),
                before: (self.doc.at, self.doc.anchor),
                after: at,
                row,
                reserved: 8192,
            });
        }
        let g = self.undo.last_mut().unwrap();
        g.after = at;
        g.row = g.row.min(row);
        // Budget changed payload plus an allowance for the copied tree path.
        g.reserved += changed;
        let mut used = self.undo.iter().map(|g| g.reserved).sum::<usize>();
        while self.undo.len() > 32 || used > HISTORY_BYTES {
            used -= self.undo.remove(0).reserved;
        }
        self.group = kind;
        self.fences.invalidate(row);
        self.doc.at = at;
        self.doc.anchor = None;
    }

    fn insert(&mut self, c: char) -> bool {
        let r = self.doc.range();
        let kind = if c == '\n' || !r.is_empty() {
            Kind::Other
        } else {
            Kind::Typing
        };
        self.edit(
            r.start,
            r.end,
            c.encode_utf8(&mut [0; 4]),
            r.start + c.len_utf8(),
            kind,
        )
    }

    fn delete(&mut self, back: bool) {
        if !self.doc.range().is_empty() {
            self.put("");
            return;
        }
        let at = self.doc.at;
        if back {
            let prev = self.doc.prev();
            self.edit(prev, at, "", prev, Kind::Backspace);
        } else {
            self.edit(at, self.doc.next(), "", at, Kind::Delete);
        }
    }

    fn put(&mut self, s: &str) -> bool {
        let r = self.doc.range();
        self.replace(r.start, r.end, s, r.start + s.len())
    }

    fn copy(&mut self, cut: bool) {
        let r = self.doc.range();
        if !r.is_empty() {
            self.clipboard = self.doc.text.byte_slice(r).into();
            if cut {
                self.put("");
            }
        }
    }

    fn paste(&mut self) -> bool {
        let clipboard = core::mem::take(&mut self.clipboard);
        let ok = clipboard.is_empty() || self.put(&clipboard);
        self.clipboard = clipboard;
        ok
    }
    fn wrap(&mut self, mark: &str) -> bool {
        let r = self.doc.range();
        // Only insert the delimiters. Keep the interior leaves shared.
        let extra = mark.len() * 2;
        if self.format.size(&self.doc.text) + extra > LIMIT {
            return false;
        }
        self.record(r.start, r.end + mark.len(), Kind::Other, extra);
        let text = &mut self.doc.text;
        text.insert(text.byte_to_char(r.end), mark);
        text.insert(text.byte_to_char(r.start), mark);
        true
    }

    fn toggle(&mut self) {
        let start = self.doc.start();
        let line = self.doc.text.byte_slice(start..self.doc.end());
        let prefix: String = line.chars().take(6).collect();
        if let Some(done) = task(&prefix) {
            self.replace(
                start + 3,
                start + 4,
                if done { " " } else { "x" },
                self.doc.at,
            );
        }
    }

    fn history(&mut self, redo: bool) {
        self.group = Kind::Other;
        let (from, to) = if redo {
            (&mut self.redo, &mut self.undo)
        } else {
            (&mut self.undo, &mut self.redo)
        };
        if let Some(mut group) = from.pop() {
            self.fences.invalidate(group.row);
            core::mem::swap(&mut self.doc, &mut group.alternate);
            if redo {
                self.doc.at = group.after;
                self.doc.anchor = None;
            } else {
                (self.doc.at, self.doc.anchor) = group.before;
            }
            to.push(group);
        }
    }
}

fn task(line: &str) -> Option<bool> {
    let mark = line.strip_prefix("- [")?;
    if mark.starts_with(" ] ") {
        Some(false)
    } else if mark.starts_with("x] ") || mark.starts_with("X] ") {
        Some(true)
    } else {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn selection_undo() {
        let mut e = Editor::new("日本語", false);
        assert!(!e.ime.pending());
        assert!(!e.source && e.first == 0 && e.wrapped == 0);
        e.doc.anchor = Some(6);
        e.copy(false);
        assert_eq!(e.clipboard, "日本");
        e.wrap("**");
        assert_eq!(e.doc.text, "**日本**語");
        e.history(false);
        assert_eq!(e.doc.range(), 0..6);
        e.copy(true);
        assert_eq!(e.doc.text, "語");
        assert!(e.paste());
        assert_eq!(e.doc.text, "日本語");
    }

    #[test]
    fn wrap_large_selection_without_replacing_body() {
        let source = "日本語\n".repeat(50000);
        let mut e = Editor::new(&source, false);
        e.doc.anchor = Some(source.len());
        e.wrap("**");
        assert_eq!(e.doc.at, source.len() + 2);
        assert_eq!(e.doc.text, format!("**{source}**"));
        assert_eq!(e.undo[0].reserved, 8196);
        e.history(false);
        assert!(e.doc.text.is_instance(&e.saved));
        assert_eq!(e.doc.range(), 0..source.len());
    }
    #[test]
    fn task_and_history() {
        let mut e = Editor::new(SAMPLE, true);
        let before = e.doc.clone();
        e.toggle();
        assert_eq!(e.doc.text.byte_slice(e.doc.at..e.doc.at + 5), "- [x]");
        e.history(false);
        assert_eq!(e.doc, before);
        e.history(true);
        assert_ne!(e.doc.text, e.saved);
        e.history(false);
        e.insert('字');
        assert!(e.redo.is_empty());
    }

    #[test]
    fn unicode_edges() {
        let mut e = Editor::new("a漢\n\n123", false);
        e.doc.at = e.doc.next();
        e.doc.at = e.doc.next();
        assert_eq!(e.doc.at, 4);
        e.doc.vertical(true);
        assert_eq!(e.doc.at, 5);
        e.doc.vertical(false);
        assert_eq!(e.doc.at, 0);
        assert_eq!(e.doc.prev(), 0);
        assert!(e.insert('字'));
        assert_eq!(e.doc.prev(), 0);
    }

    #[test]
    fn history_tracks_edits_and_encoded_limit() {
        let s = format!("\u{feff}\r\n{}", "x".repeat(LIMIT - 6));
        let (format, body) = document::Encoding::decode(s.as_bytes()).unwrap();
        let mut e = Editor::new(&body, false);
        e.format = format;
        assert!(!e.insert('\n'));
        assert!(e.insert('a'));
        assert!(e.undo[0].alternate.text.is_instance(&e.saved));
        e.history(false);
        assert_eq!(e.doc.text, body);
        e.history(true);
        assert_eq!(e.format.encode(&e.doc.text).unwrap().len(), LIMIT);
        for _ in 0..4 {
            assert!(e.replace(0, body.len(), &body, 0));
        }
        assert_eq!(e.undo.len(), 3);
    }
    #[test]
    fn groups_and_saved_versions() {
        let mut e = Editor::new("日本", false);
        let original = e.saved.clone();
        for c in "ab字".chars() {
            assert!(e.insert(c));
        }
        assert_eq!(e.undo.len(), 1);
        e.history(false);
        assert!(e.doc.text.is_instance(&original));
        e.history(true);
        assert_eq!(e.doc.text, "ab字日本");
        e.delete(true);
        e.delete(true);
        assert_eq!(e.doc.text, "a日本");
        e.history(false);
        assert_eq!(e.doc.text, "ab字日本");
        e.delete(false);
        e.delete(false);
        assert_eq!(e.doc.text, "ab字");
        e.history(false);
        assert_eq!(e.doc.text, "ab字日本");
        assert_eq!(original, "日本");
    }
    #[test]
    fn snapshot_survives_later_edits_and_cursor_motion() {
        let mut e = Editor::new("文書", false);
        e.doc.anchor = Some(6);
        assert!(e.put("新"));
        let snapshot = e.doc.text.clone();
        assert!(e.insert('規'));
        e.saved = snapshot;
        assert_eq!(e.format.encode(&e.saved).unwrap(), "新".as_bytes());
        assert!(!e.doc.text.is_instance(&e.saved));
        e.history(false);
        assert!(e.doc.text.is_instance(&e.saved));
        e.history(false);
        assert_eq!(e.doc.range(), 0..6);
        e.doc.anchor = None;
        e.doc.at = 6;
        e.history(true);
        assert_eq!(e.doc.at, 3);
        e.history(false);
        assert_eq!((e.doc.at, e.doc.anchor), (0, Some(6)));
    }

    #[test]
    fn limit_is_atomic() {
        let mut e = Editor::new(&"x".repeat(LIMIT), false);
        assert!(!e.insert('文'));
        assert!(e.undo.is_empty());
        assert_eq!(e.doc.text, e.saved);
    }
}
