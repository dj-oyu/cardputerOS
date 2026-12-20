#![cfg_attr(not(test), no_std)]

extern crate alloc;
mod document;
mod ime;
mod romaji;
use alloc::{string::String, vec::Vec};

#[cfg(not(test))]
mod platform;

const LIMIT: usize = 16384;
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
    text: String,
    at: usize,
    anchor: Option<usize>,
}

struct Editor {
    doc: Doc,
    saved: String,
    undo: Vec<Doc>,
    redo: Vec<Doc>,
    source: bool,
    first: usize,
    clipboard: String,
    ime: ime::Ime,
}

impl Doc {
    fn range(&self) -> core::ops::Range<usize> {
        let a = self.anchor.unwrap_or(self.at);
        a.min(self.at)..a.max(self.at)
    }
    fn start(&self) -> usize {
        self.text[..self.at].rfind('\n').map_or(0, |i| i + 1)
    }

    fn end(&self) -> usize {
        self.at
            + self.text[self.at..]
                .find('\n')
                .unwrap_or(self.text.len() - self.at)
    }

    fn prev(&self) -> usize {
        self.text[..self.at]
            .char_indices()
            .next_back()
            .map_or(0, |(i, _)| i)
    }

    fn next(&self) -> usize {
        self.at
            + self.text[self.at..]
                .chars()
                .next()
                .map_or(0, char::len_utf8)
    }

    fn vertical(&mut self, down: bool) {
        let col = self.text[self.start()..self.at].chars().count();
        if down {
            let end = self.end();
            if end == self.text.len() {
                return;
            }
            self.at = end + 1;
        } else {
            let start = self.start();
            if start == 0 {
                return;
            }
            self.at = start - 1;
            self.at = self.start();
        }
        self.at += self.text[self.at..self.end()]
            .chars()
            .take(col)
            .map(char::len_utf8)
            .sum::<usize>();
    }
}

impl Editor {
    fn new(text: &str, sample: bool) -> Self {
        let at = if sample {
            text.find("- [ ]").unwrap_or(0)
        } else {
            0
        };
        Self {
            doc: Doc {
                text: text.into(),
                at,
                anchor: None,
            },
            saved: text.into(),
            undo: Vec::new(),
            redo: Vec::new(),
            first: 0,
            source: false,
            clipboard: String::new(),
            ime: ime::Ime::default(),
        }
    }

    fn replace(&mut self, start: usize, end: usize, value: &str, at: usize) -> bool {
        if self.doc.text.len() - (end - start) + value.len() > LIMIT {
            return false;
        }
        if start == end && value.is_empty() {
            return true;
        }
        if self.undo.len() == 32 {
            self.undo.remove(0);
        }
        self.undo.push(self.doc.clone());
        self.redo.clear();
        self.doc.text.replace_range(start..end, value);
        self.doc.at = at;
        self.doc.anchor = None;
        true
    }

    fn insert(&mut self, c: char) -> bool {
        self.put(c.encode_utf8(&mut [0; 4]))
    }

    fn put(&mut self, s: &str) -> bool {
        let r = self.doc.range();
        self.replace(r.start, r.end, s, r.start + s.len())
    }

    fn copy(&mut self, cut: bool) {
        let r = self.doc.range();
        if !r.is_empty() {
            self.clipboard = self.doc.text[r].into();
            if cut {
                self.put("");
            }
        }
    }

    fn wrap(&mut self, mark: &str) -> bool {
        let r = self.doc.range();
        let body = &self.doc.text[r.clone()];
        let text = alloc::format!("{mark}{body}{mark}");
        self.replace(r.start, r.end, &text, r.end + mark.len())
    }

    fn toggle(&mut self) {
        let start = self.doc.start();
        let line = &self.doc.text[start..self.doc.end()];
        if let Some(done) = task(line) {
            self.replace(
                start + 3,
                start + 4,
                if done { " " } else { "x" },
                self.doc.at,
            );
        }
    }

    fn history(&mut self, redo: bool) {
        let (from, to) = if redo {
            (&mut self.redo, &mut self.undo)
        } else {
            (&mut self.undo, &mut self.redo)
        };
        if let Some(old) = from.pop() {
            to.push(core::mem::replace(&mut self.doc, old));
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
        assert!(!e.source && e.first == 0);
        e.doc.anchor = Some(6);
        e.copy(false);
        assert_eq!(e.clipboard, "日本");
        e.wrap("**");
        assert_eq!(e.doc.text, "**日本**語");
        e.history(false);
        assert_eq!(e.doc.range(), 0..6);
        e.copy(true);
        assert_eq!(e.doc.text, "語");
        assert!(e.put(&e.clipboard.clone()));
        assert_eq!(e.doc.text, "日本語");
    }

    #[test]
    fn task_and_history() {
        let mut e = Editor::new(SAMPLE, true);
        let before = e.doc.clone();
        e.toggle();
        assert!(e.doc.text[e.doc.at..].starts_with("- [x]"));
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
    fn limit_is_atomic() {
        let mut e = Editor::new(&"x".repeat(LIMIT), false);
        assert!(!e.insert('文'));
        assert!(e.undo.is_empty());
        assert_eq!(e.doc.text, e.saved);
    }
}
