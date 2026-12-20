use super::*;
use alloc::format;

#[derive(Default, Clone, Copy)]
pub(super) struct Encoding {
    bom: bool,
    crlf: bool,
}

impl Encoding {
    pub(super) fn decode(bytes: &[u8]) -> Result<(Self, String), &'static str> {
        let s = core::str::from_utf8(bytes).map_err(|_| "Not UTF-8")?;
        let bom = s.starts_with('\u{feff}');
        let s = s.strip_prefix('\u{feff}').unwrap_or(s);
        if s.contains('\0') {
            return Err("Binary file");
        }
        let crlf = s.contains("\r\n");
        let body = if crlf {
            s.replace("\r\n", "\n")
        } else {
            s.into()
        };
        if body.contains('\r') || (crlf && body.len() + body.matches('\n').count() != s.len()) {
            return Err("Mixed or unsupported newlines");
        }
        Ok((Self { bom, crlf }, body))
    }
    pub(super) fn encode(self, body: &str) -> Result<Vec<u8>, &'static str> {
        let mut bytes = Vec::new();
        if self.bom {
            bytes.extend_from_slice(b"\xef\xbb\xbf")
        }
        for &b in body.as_bytes() {
            if b == b'\n' && self.crlf {
                bytes.push(b'\r')
            }
            bytes.push(b);
        }
        if bytes.len() > LIMIT {
            return Err("Encoded file exceeds 16 KiB");
        }
        Ok(bytes)
    }
}

// Accept a relative name below /sd, with no silently normalised FAT components.
pub(super) fn new_path(input: &str) -> Result<String, &'static str> {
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
    let mut path = format!("/sd/{input}");
    let leaf = input.rsplit('/').next().unwrap();
    if let Some((stem, ext)) = leaf.rsplit_once('.') {
        if stem.is_empty()
            || !(ext.eq_ignore_ascii_case("md") || ext.eq_ignore_ascii_case("markdown"))
        {
            return Err("Use .md or .markdown");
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
        if needle.is_empty() {
            return false;
        }
        let start = self.range().end;
        let pos = self.text[start..]
            .find(needle)
            .map(|i| i + start)
            .or_else(|| self.text.find(needle));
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
    use super::*;
    #[test]
    fn backwards_selection_skips_the_selected_match() {
        let mut e = Editor::new("変換のテスト変換", false);
        e.doc.anchor = Some(e.doc.text.len());
        e.doc.at = e.doc.text.len() - "変換".len();
        assert!(e.doc.find_next("変換"));
        assert_eq!(e.doc.range(), 0.."変換".len());
    }
    #[test]
    fn format_roundtrip() {
        for text in ["", "\u{feff}新規\r\n行末", "a\nb\n", "\r\n", "\u{feff}a"] {
            let (fmt, body) = Encoding::decode(text.as_bytes()).unwrap();
            assert_eq!(fmt.encode(&body).unwrap(), text.as_bytes());
        }
        for invalid in [&b"a\nb\r\n"[..], b"a\rb", b"\xff", b"a\0b"] {
            assert!(Encoding::decode(invalid).is_err());
        }
        assert!(Encoding {
            bom: true,
            crlf: true
        }
        .encode(&"\n".repeat(LIMIT / 2))
        .is_err());
    }
    #[test]
    fn relative_paths() {
        assert_eq!(new_path("notes/買い物").unwrap(), "/sd/notes/買い物.md");
        assert_eq!(new_path("todo.MD").unwrap(), "/sd/todo.MD");
        for path in [
            "/sd/a", "../x", "a//b", "a/..", "foo.txt", "a\\b", "x. ", ".md", "x:y", "",
        ] {
            assert!(new_path(path).is_err(), "{path}");
        }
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
