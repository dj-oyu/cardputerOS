use super::*;
use alloc::format;

#[cfg(any(typescript, test))]
pub(super) fn ts_range(text: &Rope, [start, length]: [u32; 2]) -> Option<core::ops::Range<usize>> {
    let byte = |u: u32| {
        let ch = text.try_utf16_cu_to_char(u as usize).ok()?;
        Some(text.char_to_byte(ch))
    };
    Some(byte(start)?..byte(start.checked_add(length)?)?)
}

#[derive(Default, Clone, Copy)]
pub(super) struct Encoding {
    bom: bool,
    crlf: bool,
}

impl Encoding {
    pub(super) fn fits(
        self,
        bytes: usize,
        lines: &Rope,
        start: usize,
        end: usize,
        value: &str,
    ) -> bool {
        let extra = if self.crlf {
            lines.len_lines() - 1 - (lines.byte_to_line(end) - lines.byte_to_line(start))
                + value.matches('\n').count()
        } else {
            0
        };
        bytes + extra + if self.bom { 3 } else { 0 } <= LIMIT
    }
    // Decode directly into the tree. Keep at most three pending UTF-8 bytes
    // at the front of the same buffer and carry CR state independently.
    pub(super) fn read(
        mut remaining: usize,
        buf: &mut [u8],
        mut read: impl FnMut(&mut [u8]) -> bool,
    ) -> Result<(Self, Rope), &'static str> {
        if remaining > LIMIT || buf.len() < 4 {
            return Err("Invalid input size");
        }
        let mut builder = ropey::RopeBuilder::new();
        let mut format = Self::default();
        let mut pending = 0;
        let mut first = true;
        let mut cr = false;
        let mut lf = false;
        while remaining != 0 {
            let n = remaining.min(buf.len() - pending);
            if !read(&mut buf[pending..pending + n]) {
                return Err("Read failed");
            }
            remaining -= n;
            let len = pending + n;
            let valid = match core::str::from_utf8(&buf[..len]) {
                Ok(_) => len,
                Err(e) if remaining != 0 && e.error_len().is_none() => e.valid_up_to(),
                _ => return Err("Not UTF-8"),
            };
            if first {
                format.bom = buf[..valid].starts_with(b"\xef\xbb\xbf");
            }
            let start = if first && format.bom { 3 } else { 0 };
            first = false;
            let mut out = start;
            for i in start..valid {
                let b = buf[i];
                if cr && b != b'\n' {
                    return Err("Mixed or unsupported newlines");
                }
                match b {
                    0 => return Err("Binary file"),
                    b'\r' => {
                        cr = true;
                        continue;
                    }
                    b'\n' => {
                        format.crlf |= cr;
                        lf |= !cr;
                        if lf && format.crlf {
                            return Err("Mixed or unsupported newlines");
                        }
                        cr = false;
                    }
                    _ => {}
                }
                buf[out] = b;
                out += 1;
            }
            builder.append(core::str::from_utf8(&buf[start..out]).map_err(|_| "Not UTF-8")?);
            buf.copy_within(valid..len, 0);
            pending = len - valid;
            #[cfg(not(test))]
            if remaining > 0 {
                unsafe { crate::platform::cz_yield() }
            }
        }
        if cr {
            return Err("Mixed or unsupported newlines");
        }
        Ok((format, builder.finish()))
    }

    #[cfg(test)]
    pub(super) fn decode(mut bytes: &[u8]) -> Result<(Self, String), &'static str> {
        let (fmt, text) = Self::read(bytes.len(), &mut [0; 4096], |part| {
            part.copy_from_slice(&bytes[..part.len()]);
            bytes = &bytes[part.len()..];
            true
        })?;
        Ok((fmt, text.into()))
    }

    // Read from a frozen version for both conflict detection and saving.
    pub(super) fn encoded(self, body: &Rope) -> impl Iterator<Item = u8> + '_ {
        let prefix = if self.bom { &b"\xef\xbb\xbf"[..] } else { &[] };
        prefix.iter().copied().chain(
            body.chunks()
                .enumerate()
                .flat_map(|(i, s)| {
                    checkpoint(i);
                    s.bytes()
                })
                .flat_map(move |b| {
                    (self.crlf && b == b'\n')
                        .then_some(b'\r')
                        .into_iter()
                        .chain(core::iter::once(b))
                }),
        )
    }

    pub(super) fn size(self, body: &Rope) -> usize {
        body.len_bytes()
            + if self.bom { 3 } else { 0 }
            + if self.crlf { body.len_lines() - 1 } else { 0 }
    }

    pub(super) fn stream(
        self,
        body: &Rope,
        buf: &mut [u8],
        mut send: impl FnMut(&[u8]) -> bool,
    ) -> Result<(), &'static str> {
        let mut remaining = self.size(body);
        if remaining > LIMIT || buf.is_empty() {
            return Err("Invalid output size");
        }
        let mut bytes = self.encoded(body);
        while remaining > 0 {
            let n = remaining.min(buf.len());
            for b in &mut buf[..n] {
                *b = bytes.next().ok_or("Short encoding")?;
            }
            if !send(&buf[..n]) {
                return Err("Write failed");
            }
            remaining -= n;
        }
        Ok(())
    }

    #[cfg(test)]
    pub(super) fn encode(self, body: &Rope) -> Result<Vec<u8>, &'static str> {
        let mut bytes = Vec::new();
        self.stream(body, &mut [0; 4096], |chunk| {
            bytes.extend_from_slice(chunk);
            true
        })?;
        Ok(bytes)
    }
}

// Relative names live below /sd. Worktree names must be explicit.
pub(super) fn new_path(input: &str) -> Result<String, &'static str> {
    #[cfg(czgitfs)]
    let (root, input) = match input.strip_prefix("/wt/") {
        Some(name) if name.contains('/') => ("/wt", name),
        Some(_) => return Err("Use /wt/tree/file"),
        None => ("/sd", input),
    };
    #[cfg(not(czgitfs))]
    let root = "/sd";
    for part in input.split('/') {
        if part.is_empty()
            || part.starts_with(' ')
            || part.ends_with([' ', '.'])
            || part
                .chars()
                .any(|c| c.is_control() || "\\:*?\"<>|".contains(c))
        {
            return Err("Invalid file name");
        }
    }
    let mut path = format!("{root}/{input}");
    let leaf = input.rsplit('/').next().unwrap();
    if let Some((stem, ext)) = leaf.rsplit_once('.') {
        if stem.is_empty()
            || !(ext.eq_ignore_ascii_case("md")
                || ext.eq_ignore_ascii_case("markdown")
                || ext.eq_ignore_ascii_case("c")
                || ext.eq_ignore_ascii_case("ts")
                || ext.eq_ignore_ascii_case("js")
                || ext.eq_ignore_ascii_case("mjs")
                || ext.eq_ignore_ascii_case("tsx")
                || ext.eq_ignore_ascii_case("jsx"))
        {
            return Err("Use .md .c .js .mjs .ts .tsx .jsx");
        }
    } else {
        path.push_str(".md")
    }
    if path.len() > 507 || path.rsplit('/').next().unwrap().len() > 250 {
        return Err("Name too long");
    }
    Ok(path)
}

impl Doc {
    pub(super) fn find_next(&mut self, needle: &str) -> bool {
        if needle.is_empty() || needle.len() > self.text.len_bytes() {
            return false;
        }
        let start = self.range().end;
        // Keep partial matches across Rope leaves, including UTF-8 queries.
        let pattern = needle.as_bytes();
        if pattern.len() == self.text.len_bytes() {
            if self.text != needle {
                return false;
            }
            self.anchor = Some(0);
            self.at = pattern.len();
            return true;
        }
        // Prompt queries fit on the stack. Longer selections are bounded by LIMIT.
        let mut short = [0u32; 256];
        let mut long;
        let prefix: &mut [u32] = if pattern.len() <= short.len() {
            &mut short
        } else {
            long = alloc::vec![0u32;pattern.len()];
            &mut long
        };
        let advance = |mut n: usize, b: u8, table: &[u32]| {
            while n > 0 && pattern[n] != b {
                n = table[n - 1] as usize;
            }
            n + usize::from(pattern[n] == b)
        };
        for i in 1..pattern.len() {
            #[cfg(not(test))]
            if i % 16384 == 0 {
                unsafe { crate::platform::cz_yield() }
            }
            prefix[i] = advance(prefix[i - 1] as usize, pattern[i], prefix) as u32;
        }
        let find = |mut offset: usize| {
            let mut matched = 0;
            for (i, chunk) in self.text.byte_slice(offset..).chunks().enumerate() {
                checkpoint(i);
                for b in chunk.bytes() {
                    offset += 1;
                    matched = advance(matched, b, prefix);
                    if matched == pattern.len() {
                        return Some(offset - matched);
                    }
                }
            }
            None
        };
        let pos = find(start).or_else(|| if start == 0 { None } else { find(0) });
        if let Some(pos) = pos {
            self.anchor = Some(pos);
            self.at = pos + needle.len();
            return true;
        }
        false
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn ts_offsets_are_utf16_units() {
        let text = Rope::from_str("日本😀\nlet 名前 = 0");
        let span = ts_range(&text, [9, 2]).unwrap();
        assert_eq!(text.byte_slice(span), "名前");
        assert_eq!(ts_range(&text, [4, 0]), Some(10..10));
        assert_eq!(ts_range(&text, [u32::MAX, 0]), None);
        assert_eq!(ts_range(&text, [1, u32::MAX]), None);
    }
    use super::*;
    #[test]
    fn backwards_selection_skips_the_selected_match() {
        let mut e = Editor::new("変換のテスト変換", false);
        e.doc.anchor = Some(e.doc.text.len_bytes());
        e.doc.at = e.doc.text.len_bytes() - "変換".len();
        assert!(e.doc.find_next("変換"));
        assert_eq!(e.doc.range(), 0.."変換".len());
    }
    #[test]
    fn format_roundtrip() {
        for text in ["", "\u{feff}新規\r\n行末", "a\nb\n", "\r\n", "\u{feff}a"] {
            let (fmt, body) = Encoding::decode(text.as_bytes()).unwrap();
            assert_eq!(fmt.size(&Rope::from_str(&body)), text.len());
            assert_eq!(fmt.encode(&Rope::from_str(&body)).unwrap(), text.as_bytes());
        }
        for invalid in [&b"a\nb\r\n"[..], b"a\rb", b"\xff", b"a\0b"] {
            assert!(Encoding::decode(invalid).is_err());
        }
        assert!(Encoding {
            bom: true,
            crlf: true
        }
        .encode(&Rope::from_str(&"\n".repeat(LIMIT / 2)))
        .is_err());
    }
    #[test]
    fn stream_boundaries() {
        let text = "\u{feff}aあ𠮷\r\nb\r\n中".repeat(7);
        for size in 4..21 {
            let mut buf = vec![0; size];
            let mut source = text.as_bytes();
            let (format, rope) = Encoding::read(source.len(), &mut buf, |part| {
                part.copy_from_slice(&source[..part.len()]);
                source = &source[part.len()..];
                true
            })
            .unwrap();
            let mut out = Vec::new();
            format
                .stream(&rope, &mut buf, |part| {
                    out.extend_from_slice(part);
                    true
                })
                .unwrap();
            assert_eq!(out, text.as_bytes());
            assert!(format.stream(&rope, &mut buf, |_| false).is_err());
        }
        for invalid in [
            &b"abc\r\nx\n"[..],
            b"abc\r",
            b"abc\r\r\n",
            b"abcd\xf0\x90",
            b"abc\xe3\x81\x7f",
        ] {
            let mut source = invalid;
            assert!(Encoding::read(source.len(), &mut [0; 4], |part| {
                part.copy_from_slice(&source[..part.len()]);
                source = &source[part.len()..];
                true
            })
            .is_err());
        }
    }

    #[test]
    fn relative_paths() {
        assert_eq!(new_path("notes/買い物").unwrap(), "/sd/notes/買い物.md");
        assert_eq!(new_path("src/test.TS").unwrap(), "/sd/src/test.TS");
        assert_eq!(new_path("src/App.TSX").unwrap(), "/sd/src/App.TSX");
        assert_eq!(new_path("view.jsx").unwrap(), "/sd/view.jsx");
        assert_eq!(new_path("app.js").unwrap(), "/sd/app.js");
        assert_eq!(new_path("gl/cube.c").unwrap(), "/sd/gl/cube.c");
        assert_eq!(new_path("app.mjs").unwrap(), "/sd/app.mjs");
        assert_eq!(new_path("todo.MD").unwrap(), "/sd/todo.MD");
        #[cfg(czgitfs)]
        assert_eq!(new_path("/wt/radio/src/main.js").unwrap(), "/wt/radio/src/main.js");
        #[cfg(not(czgitfs))]
        assert!(new_path("/wt/radio/src/main.js").is_err());
        for path in ["/wt/", "/wt/tree", "/wt/tree/../other.js", "/wt//x", "/wt/tree/a//b"] {
            assert!(new_path(path).is_err(), "{path}");
        }
        for path in [
            "/sd/a", "../x", "a//b", "a/..", "foo.txt", "a\\b", "x. ", ".md", "x:y", "",
        ] {
            assert!(new_path(path).is_err(), "{path}");
        }
    }
    #[test]
    fn find_across_leaves() {
        let mut e = Editor::new(&"日本語abc".repeat(1800), false);
        let size = e.doc.text.chunks().next().unwrap().len();
        let pivot = e.doc.text.byte_to_char(size);
        let needle = String::from(e.doc.text.slice(pivot - 2..pivot + 500));
        e.doc.at = e.doc.text.char_to_byte(pivot - 2);
        assert!(e.doc.find_next(&needle));
        assert_eq!(e.doc.text.byte_slice(e.doc.range()), needle.as_str());
        assert!(e.doc.range().start < size && e.doc.at > size);
    }
    #[test]
    fn find_wraps_on_utf8_boundaries() {
        let mut e = Editor::new("日あ日", false);
        for expected in [0..3, 6..9, 0..3] {
            assert!(e.doc.find_next("日"));
            assert_eq!(e.doc.range(), expected);
        }
        assert!(!e.doc.find_next("本"));
        assert_eq!(e.doc.range(), 0..3);
    }
}
