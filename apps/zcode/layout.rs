use super::*;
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
fn row_height(_style: usize) -> i32 {
    #[cfg(atlas)]
    {
        if atlas::smooth() {
            [12, 12, 17, 15, 12, 12][_style]
        } else {
            13
        }
    }
    #[cfg(not(atlas))]
    {
        16
    }
}

struct Row {
    error: bool,
    insertion: bool,
    y: i32,
    h: i32,
    number: usize,
    start: i32,
    end: i32,
    active: bool,
    deco: Deco,
}
struct Letter {
    #[cfg(inlays)]
    virtual_text: bool,
    error: bool,
    selected: bool,
    ch: char,
    x: i32,
    row: u16,
    style: u8,
    fg: u16,
    link: bool,
    advance: i32,
}

impl Letter {
    fn source(&self) -> bool {
        #[cfg(inlays)]
        if self.virtual_text {
            return false;
        }
        true
    }
}

// The editor owns one scratch area while foregrounded. HOME drops it.
#[derive(Default)]
pub(super) struct Frame {
    #[cfg(inlays)]
    pub(super) hints: inlay::State,
    #[cfg(typescript)]
    pub(super) popup: check::Popup,
    #[cfg(typescript)]
    pub(super) caret: (i32, i32),
    pub(super) error: Option<core::ops::Range<usize>>,
    view: Layout,
    line: String,
    pub(super) label: String,
    small_frames: u8,
}

#[derive(Default)]
pub(super) struct Layout {
    deadline: u64,
    rows: Vec<Row>,
    letters: Vec<Letter>,
    caret: (i32, usize),
}
impl Layout {
    #[cfg(inlays)]
    pub(super) fn glyph(&self, i: usize) -> (i32, i32, i32, i32, i32, bool) {
        let a = &self.letters[i];
        let r = &self.rows[a.row as usize];
        (a.x, r.y, a.advance, r.h, r.end, a.error || r.insertion)
    }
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
            error: false,
            insertion: false,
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
            #[cfg(inlays)]
            virtual_text: false,
            error: false,
            selected: false,
            ch,
            x: r.end,
            row: row as u16,
            style: style as u8,
            fg,
            link,
            advance: w,
        });
        r.end += w;
    }

    fn typescript(
        &mut self,
        s: &str,
        number: usize,
        at: Option<usize>,
        c_source: bool,
        #[cfg(inlays)] hints: &mut inlay::State,
        #[cfg(inlays)] off: usize,
    ) {
        self.push(
            number,
            row_height(1),
            9 + 6 * (number.ilog10() as i32 + 1).max(3),
            at.is_some(),
            Deco::None,
        );
        let mut iter = s.char_indices().peekable();
        let mut quote = None;
        let mut escape = false;
        let mut comment = false;
        while let Some((i, c)) = iter.next() {
            let color = if comment || (quote.is_none() && s[i..].starts_with("//")) {
                comment = true;
                DIM
            } else if let Some(q) = quote {
                if !escape && c == q {
                    quote = None;
                }
                escape = !escape && c == '\\';
                GREEN
            } else if matches!(c, '\'' | '"' | '`') {
                quote = Some(c);
                GREEN
            } else if c.is_alphabetic() || matches!(c, '_' | '$') {
                let end = s[i..]
                    .find(|ch: char| !ch.is_alphanumeric() && !matches!(ch, '_' | '$'))
                    .map_or(s.len(), |n| i + n);
                let color = match &s[i..end] {
                    "int" | "float" | "double" | "char" | "unsigned" | "signed" | "short" | "long"
                    | "bool" | "NULL" | "void" | "vec2" | "vec3" | "vec4" | "ivec2" | "ivec3" | "ivec4"
                    | "mat2" | "mat3" | "mat4" if c_source => CODE,
                    "struct" | "typedef" | "enum" | "static" | "do" | "switch" | "case" | "break"
                    | "continue" | "sizeof" | "define" | "include" | "uniform" | "in" | "out" | "inout"
                    | "discard" if c_source => BLUE,
                    "const" | "let" | "var" | "if" | "for" | "while" | "else" | "return"
                    | "class" | "function" | "import" | "export" | "from" | "interface"
                    | "type" | "async" | "await" | "new" | "extends" | "as" | "throw"
                    | "default" => BLUE,
                    "string" | "number" | "boolean" | "void" | "any" | "unknown" | "never"
                    | "true" | "false" | "null" | "undefined" => CODE,
                    _ => FG,
                };
                self.add(c, 1, color, false, at == Some(i));
                while let Some((j, ch)) = iter.next_if(|(j, _)| *j < end) {
                    self.add(ch, 1, color, false, at == Some(j));
                }
                #[cfg(inlays)]
                if let Some(ty) = hints.identifier(
                    off + i,
                    off + end,
                    self.letters.len(),
                    &s[i..end],
                    at.is_some_and(|pos| (i..end).contains(&pos)),
                ) {
                    let first = self.letters.len();
                    for c in ": ".chars().chain(ty.chars()) {
                        self.add(c, 1, DIM, false, false);
                    }
                    for glyph in &mut self.letters[first..] {
                        glyph.virtual_text = true;
                    }
                }
                continue;
            } else if c.is_ascii_digit() {
                CODE
            } else if c_source && c == '#' {
                BLUE
            } else {
                FG
            };
            self.add(
                if c == '\t' { ' ' } else { c },
                1,
                color,
                false,
                at == Some(i),
            );
        }
        if at == Some(s.len()) {
            self.caret = (self.rows.last().unwrap().end, self.rows.len() - 1)
        }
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
        let mut start = if source {
            9 + 6 * (number.ilog10() as i32 + 1).max(3)
        } else {
            10
        };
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
        } else {
            row_height(style)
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

pub(super) fn document(e: &mut Editor, row: usize, frame: &mut Frame, ts: bool, c: bool, diagnostic: bool) {
    // Keep the insertion point above the composition strip, including on
    // the last wrapped segment of a long line.
    let bottom = if e.ime.pending() {
        141
    } else if diagnostic {
        133
    } else {
        157
    };
    let Frame {
        error,
        view,
        line: buffer,
        label,
        small_frames,
        ..
    } = frame;
    #[cfg(inlays)]
    frame.hints.begin(&e.doc.text);
    view.deadline = unsafe { cz_time_us() } + 4000;
    view.rows.clear();
    view.letters.clear();
    view.caret = (0, 0);
    let range = e.doc.range();
    // At most 72 two-pixel fence rows fit on screen.
    let mut from = e.first.min(row).max(row.saturating_sub(72));
    while from < row && e.doc.text.line_to_byte(row) - e.doc.text.line_to_byte(from) > 8192 {
        from += 1;
    }
    let rope = &e.doc.text;
    let mut fenced = !ts && e.fences.before(rope, from);
    for i in from..rope.len_lines() {
        let mut off = rope.line_to_byte(i);
        let mut end = e.doc.line_end(i);
        let marker = rope.byte_slice(off..end).bytes().take(3).eq([0x60; 3]);
        const WINDOW: usize = 4096;
        let long = end - off > WINDOW;
        if long {
            let left = e.doc.at.saturating_sub(off + WINDOW / 2) / 1024 * 1024;
            off = rope.char_to_byte(rope.byte_to_char((off + left).min(end - WINDOW)));
            end = rope.char_to_byte(rope.byte_to_char(off + WINDOW));
        }
        let part = rope.byte_slice(off..end);
        let s = if let Some(s) = part.as_str() {
            s
        } else {
            buffer.clear();
            buffer.extend(part.chunks());
            buffer.as_str()
        };
        let selected = !range.is_empty() && range.start <= off + s.len() && range.end > off;
        let first = view.letters.len();
        let cursor = (i == row).then(|| e.doc.at - off);
        if ts {
            view.typescript(
                s,
                i + 1,
                cursor,
                c,
                #[cfg(inlays)]
                &mut frame.hints,
                #[cfg(inlays)]
                off,
            );
            if let Some(span) = error.as_ref() {
                if span.start <= end && span.end >= off {
                    for ((j, _), a) in s
                        .char_indices()
                        .zip(view.letters[first..].iter_mut().filter(|a| a.source()))
                    {
                        if span.contains(&(off + j)) || (span.is_empty() && span.start == off + j) {
                            a.error = true;
                            view.rows[a.row as usize].error = true;
                        }
                    }
                    if span.start == end && end == e.doc.line_end(i) {
                        let r = view.rows.last_mut().unwrap();
                        r.insertion = true;
                        r.error = true;
                    }
                }
            }
        } else {
            view.parse(s, i + 1, e.source || selected || long, cursor, fenced);
            fenced ^= marker;
        }
        if selected {
            for ((j, _), a) in s
                .char_indices()
                .zip(view.letters[first..].iter_mut().filter(|a| a.source()))
            {
                a.selected = range.contains(&(off + j));
            }
        }
        if i > row && view.rows.last().unwrap().y > view.rows[view.caret.1].y + 144 {
            break;
        }
    }
    let (cx, ci) = view.caret;
    let cursor = &view.rows[ci];
    let mut first = if from == e.first {
        e.wrapped.min(ci)
    } else {
        0
    };
    while cursor.y + cursor.h - view.rows[first].y > bottom - 13 {
        first += 1
    }
    let mut line = first;
    while view.rows[line].number == 0 {
        line -= 1;
    }
    e.first = view.rows[line].number - 1;
    e.wrapped = first - line;
    let top = view.rows[first].y;
    let bg = |r: &Row| {
        if r.active || matches!(r.deco, Deco::Code) {
            ACTIVE
        } else {
            BG
        }
    };
    for r in &view.rows[first..] {
        let y = r.y - top + 13;
        if y + r.h > bottom {
            break;
        }
        if r.active {
            fill(0, y, 320, r.h, ACTIVE)
        }
        if (e.source || ts) && r.number > 0 {
            label.clear();
            let _ = write!(label, "{:>3}", r.number);
            text(
                1,
                y + 2,
                label,
                if r.error { ERROR } else { DIM },
                bg(r),
                true,
            );
        }
        if r.error {
            fill(r.start - 6, y + 1, 2, r.h - 2, ERROR);
        }
        if r.insertion {
            fill(r.end.min(313), y + r.h - 2, 6, 2, ERROR);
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
        let r = &view.rows[a.row as usize];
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
            a.style as usize,
            a.x,
            y,
            if a.selected { 0xffff } else { a.fg },
            color,
        );
        if a.link {
            fill(a.x, y + r.h - 2, a.advance, 1, BLUE)
        }
        if a.error {
            for x in a.x..a.x + a.advance {
                fill(x, y + r.h - 1 - ((x >> 1) & 1), 1, 1, ERROR);
            }
        }
        if matches!(r.deco, Deco::Task(true)) {
            fill(a.x, y + r.h / 2, a.advance, 1, DIM)
        }
    }
    #[cfg(inlays)]
    if ts {
        frame.hints.paint(
            view,
            top,
            bottom,
            e.doc.at,
            !frame.popup.open() && !diagnostic && !e.ime.pending() && range.is_empty(),
        );
    }
    fill(cx, cursor.y - top + 14, 1, cursor.h - 2, 0xffff);
    #[cfg(typescript)]
    {
        frame.caret = (cx, cursor.y - top + 13);
    }
    // Avoid grow/shrink oscillation when moving across a long line.
    // At most 8192 preceding bytes and two 4096-byte windows contribute
    // glyphs, so even one visual row per byte fits in u16.
    if view.letters.capacity() > 2048 && view.letters.len() <= 1024 {
        *small_frames += 1;
        if *small_frames == 32 {
            view.letters.shrink_to(1024);
            view.rows.shrink_to(64);
            *small_frames = 0;
        }
    } else {
        *small_frames = 0;
    }
}
