use super::*;
#[cfg(atlas)]
#[path = "atlas.rs"]
mod atlas;
#[cfg(atlas)]
use atlas::{advance, paint};
#[cfg(not(atlas))]
fn advance(c: char, _: usize) -> i32 {
    width(c.encode_utf8(&mut [0; 4]))
}
#[cfg(not(atlas))]
fn paint(c: char, _: usize, x: i32, y: i32, fg: u16, bg: u16) {
    text(x, y, c.encode_utf8(&mut [0; 4]), fg, bg, false);
}

#[derive(Clone, Copy)]
enum Deco {
    None,
    Heading,
    Task(bool),
    Quote,
    Bullet,
    Code,
}
struct Row {
    y: i32,
    h: i32,
    number: usize,
    start: i32,
    end: i32,
    active: bool,
    deco: Deco,
}
struct Letter {
    selected: bool,
    ch: char,
    x: i32,
    row: usize,
    style: usize,
    fg: u16,
    link: bool,
    advance: i32,
}

struct Layout {
    deadline: u64,
    rows: Vec<Row>,
    letters: Vec<Letter>,
    caret: (i32, usize),
}
impl Layout {
    fn checkpoint(&mut self) {
        let now = unsafe { cz_time_us() };
        if now >= self.deadline {
            unsafe { cz_yield() }
            self.deadline = unsafe { cz_time_us() } + 4000;
        }
    }
    fn push(&mut self, number: usize, h: i32, start: i32, active: bool, deco: Deco) {
        let y = self.rows.last().map_or(0, |r| r.y + r.h);
        self.rows.push(Row {
            number,
            y,
            h,
            start,
            end: start,
            active,
            deco,
        });
    }
    fn add(&mut self, ch: char, style: usize, fg: u16, link: bool, cursor: bool) {
        if self.letters.len() % 128 == 0 {
            self.checkpoint()
        }
        let last = self.rows.last().unwrap();
        let w = advance(ch, style).max(1);
        if last.end + w > 315 {
            let deco = match last.deco {
                Deco::Code | Deco::Quote => last.deco,
                _ => Deco::None,
            };
            self.push(0, last.h, last.start, last.active, deco);
        }
        let row = self.rows.len() - 1;
        let r = &mut self.rows[row];
        if cursor {
            self.caret = (r.end, row)
        }
        self.letters.push(Letter {
            selected: false,
            ch,
            x: r.end,
            row,
            style,
            fg,
            link,
            advance: w,
        });
        r.end += w;
    }

    fn parse(&mut self, s: &str, number: usize, source: bool, at: Option<usize>, fenced: bool) {
        let marker = s.starts_with("```");
        let active = at.is_some();
        let raw = active || source;
        let head = !fenced && (s.starts_with("# ") || s.starts_with("## "));
        let mut style = if source || marker || fenced {
            1
        } else if head {
            if s.starts_with("##") {
                3
            } else {
                2
            }
        } else {
            0
        };
        let mut fg = if head {
            if source {
                BLUE
            } else {
                0xffff
            }
        } else if marker {
            CODE
        } else {
            FG
        };
        let mut start = if source { 27 } else { 10 };
        let mut deco = Deco::None;
        let mut rest = s;
        if !raw {
            if marker {
                self.push(number, 2, start, false, deco);
                return;
            }
            if fenced {
                start += 6;
                deco = Deco::Code
            } else if head {
                rest = s.trim_start_matches('#').trim_start();
                deco = Deco::Heading
            } else if let Some(done) = task(s) {
                deco = Deco::Task(done);
                start += 13;
                rest = &s[6..];
                if done {
                    fg = DIM
                }
            } else if let Some(t) = s.strip_prefix("> ") {
                deco = Deco::Quote;
                start += 7;
                fg = DIM;
                rest = t
            } else if let Some(t) = s.strip_prefix("- ") {
                deco = Deco::Bullet;
                start += 10;
                rest = t
            }
        }
        let h = if !raw && s.is_empty() {
            6
        } else if cfg!(atlas) {
            [12, 12, 17, 15, 12, 12][style]
        } else {
            16
        };
        self.push(number, h, start, active, deco);
        if raw || fenced {
            if fenced && source {
                fg = CODE
            }
            if active && !source && !head && !fenced && !marker {
                style = 0
            }
            for (i, c) in s.char_indices() {
                let color = if source && !fenced && "#[]*>`".contains(c) {
                    BLUE
                } else {
                    fg
                };
                self.add(
                    if c == '\t' { ' ' } else { c },
                    style,
                    color,
                    false,
                    at == Some(i),
                );
            }
            if at == Some(s.len()) {
                self.caret = (self.rows.last().unwrap().end, self.rows.len() - 1)
            }
            return;
        }
        while !rest.is_empty() {
            let mut take = rest.chars().next().unwrap().len_utf8();
            let mut part = &rest[..take];
            let (mut face, mut color, mut link) = (style, fg, false);
            for (mark, f, c) in [("**", 4, 0xffff), ("`", 1, CODE), ("*", 5, fg)] {
                if let Some((body, _)) = rest.strip_prefix(mark).and_then(|t| t.split_once(mark)) {
                    face = f;
                    color = c;
                    take = body.len() + 2 * mark.len();
                    part = body;
                    break;
                }
            }
            if let Some((label, target)) = rest.strip_prefix('[').and_then(|s| s.split_once("](")) {
                if let Some(end) = target.find(')') {
                    take = label.len() + 4 + end;
                    part = label;
                    color = BLUE;
                    link = true;
                }
            }
            for ch in part.chars() {
                self.add(ch, face, color, link, false)
            }
            rest = &rest[take..];
        }
    }
}

pub(super) fn document(e: &mut Editor, row: usize) {
    // Keep the insertion point above the composition strip, including on
    // the last wrapped segment of a long line.
    let bottom = if e.ime.pending() { 141 } else { 157 };
    let mut view = Layout {
        deadline: unsafe { cz_time_us() } + 4000,
        rows: Vec::new(),
        letters: Vec::new(),
        caret: (0, 0),
    };
    let mut fenced = false;
    let col = e.doc.at - e.doc.start();
    let range = e.doc.range();
    let mut off = 0;
    for (i, s) in e.doc.text.split('\n').enumerate() {
        if i % 128 == 0 {
            view.checkpoint()
        }
        let selected = !range.is_empty() && range.start <= off + s.len() && range.end > off;
        let first = view.letters.len();
        view.parse(
            s,
            i + 1,
            e.source || selected,
            (i == row).then_some(col),
            fenced,
        );
        if selected {
            for ((j, _), a) in s.char_indices().zip(&mut view.letters[first..]) {
                a.selected = range.contains(&(off + j));
            }
        }
        off += s.len() + 1;
        if s.starts_with("```") {
            fenced = !fenced
        }
        if i > row && view.rows.last().unwrap().y > view.rows[view.caret.1].y + 144 {
            break;
        }
    }
    let (cx, ci) = view.caret;
    let cursor = &view.rows[ci];
    e.first = e.first.min(ci);
    while cursor.y + cursor.h - view.rows[e.first].y > bottom - 13 {
        e.first += 1
    }
    let top = view.rows[e.first].y;
    let bg = |r: &Row| {
        if r.active || matches!(r.deco, Deco::Code) {
            ACTIVE
        } else {
            BG
        }
    };
    for r in &view.rows[e.first..] {
        let y = r.y - top + 13;
        if y + r.h > bottom {
            break;
        }
        if r.active {
            fill(0, y, 320, r.h, ACTIVE)
        }
        if e.source && r.number > 0 {
            text(1, y + 2, &format!("{:>3}", r.number), DIM, bg(r), true);
        }
        match r.deco {
            Deco::Heading => fill(10, y + r.h - 1, 301, 1, 0x39e7),
            Deco::Task(done) => {
                fill(12, y + 2, 8, 8, if done { GREEN } else { DIM });
                if !done {
                    fill(13, y + 3, 6, 6, BG)
                }
            }
            Deco::Bullet => fill(12, y + 5, 3, 3, BLUE),
            Deco::Code => {
                fill(10, y, 302, r.h, ACTIVE);
                fill(10, y, 2, r.h, BLUE)
            }
            Deco::Quote => fill(10, y, 2, r.h, DIM),
            _ => {}
        }
    }
    for a in &view.letters {
        let r = &view.rows[a.row];
        let y = r.y - top + 13;
        if y < 13 {
            continue;
        }
        if y + r.h > bottom {
            break;
        }
        let color = if a.selected {
            fill(a.x, y, a.advance, r.h, BAR);
            BAR
        } else {
            bg(r)
        };
        paint(
            a.ch,
            a.style,
            a.x,
            y,
            if a.selected { 0xffff } else { a.fg },
            color,
        );
        if a.link {
            fill(a.x, y + r.h - 2, a.advance, 1, BLUE)
        }
        if matches!(r.deco, Deco::Task(true)) {
            fill(a.x, y + r.h / 2, a.advance, 1, DIM)
        }
    }
    fill(cx, cursor.y - top + 14, 1, cursor.h - 2, 0xffff);
}
