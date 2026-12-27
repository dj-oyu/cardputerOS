//! Per-input-context kana and SKK conversion.
#[path = "romaji.rs"]
mod romaji;
use self::romaji::{to_katakana, Kana, Romaji};
use alloc::{format, string::String, vec::Vec};
#[cfg(not(test))]
#[path = "dictionary.rs"]
mod dictionary;
#[cfg(not(test))]
pub(super) use dictionary::lookup;
#[cfg(shared_ime)]
#[path = "bridge.rs"]
mod bridge;

pub(super) const CTRL_J: i32 = -28;
const SPACE: i32 = 32;
const ENTER: i32 = 10;
const ESC: i32 = -8;
const BS: i32 = -15;
const CTRL_G: i32 = -27;

#[derive(Default)]
pub(super) struct Ime {
    kana: bool,
    kata: bool,
    rom: Romaji,
    reading: Option<String>,
    // Byte boundary in the hiragana reading and SKK's ASCII suffix key.
    okuri: Option<(usize, char)>,
    words: Vec<String>,
    index: usize,
}

pub(super) enum Action {
    Pass,
    Update,
    Insert(String),
    Notice(&'static str),
}

impl Ime {
    pub(super) fn pending(&self) -> bool {
        self.reading.is_some() || !self.rom.is_empty()
    }

    pub(super) fn label(&self) -> &'static str {
        if !self.kana {
            ""
        } else if self.kata {
            "KATA"
        } else {
            "HIRA"
        }
    }

    pub(super) fn display(&self) -> String {
        if let Some(word) = self.words.get(self.index) {
            return format!("{}/{}  {}{}", self.index + 1, self.words.len(), word, self.suffix());
        }
        let reading = self.reading.as_deref().unwrap_or("");
        let mut s = if self.kata {
            to_katakana(reading)
        } else {
            reading.into()
        };
        if let Some((at, _)) = self.okuri {
            s.insert(at, '*');
        }
        s.push_str(self.rom.pending());
        if self.reading.is_some() {
            s.insert_str(0, "> ")
        }
        s
    }

    fn suffix(&self) -> &str {
        match (&self.reading, self.okuri) {
            (Some(s), Some((at, _))) => &s[at..],
            _ => "",
        }
    }

    fn convert(&mut self, lookup: impl FnOnce(&str) -> Result<Vec<String>, &'static str>) -> Action {
        let s = self.reading.as_deref().unwrap_or("");
        if s.is_empty() { return Action::Update; }
        let result = if let Some((at, code)) = self.okuri {
            if at == s.len() { return Action::Update; }
            lookup(&format!("{}{code}", &s[..at]))
        } else {
            lookup(s)
        };
        match result {
            Ok(words) if words.is_empty() => Action::Notice("No match   Enter keeps kana"),
            Ok(words) => { self.words = words; Action::Update }
            Err(err) => Action::Notice(err),
        }
    }

    fn clear(&mut self) {
        self.okuri = None;
        self.reading = None;
        self.words.clear();
        self.index = 0;
        self.rom.clear();
    }

    fn finish(&mut self) -> Action {
        let mut out = Kana::default();
        self.rom.flush(&mut out);
        let mut value = self.words.get(self.index).cloned().unwrap_or_else(|| {
            let s = self.reading.as_deref().unwrap_or("");
            if self.kata {
                to_katakana(s)
            } else {
                s.into()
            }
        });
        if !self.words.is_empty() {
            value.push_str(self.suffix());
        }
        value.push_str(if self.kata { &out.kata } else { &out.hira });
        self.clear();
        if value.is_empty() {
            Action::Update
        } else {
            Action::Insert(value)
        }
    }

    pub(super) fn feed(
        &mut self,
        key: i32,
        lookup: impl FnOnce(&str) -> Result<Vec<String>, &'static str>,
    ) -> Action {
        if key == CTRL_J {
            if self.pending() {
                return Action::Update;
            }
            self.kana = true;
            self.kata = false;
            return Action::Update;
        }
        if !self.kana || key == -1 || key == -2 || (key == ENTER && !self.pending()) {
            return Action::Pass;
        }
        if self.pending() {
            match key {
                ESC | CTRL_G | BS if !self.words.is_empty() => {
                    self.words.clear();
                    self.index = 0;
                    return Action::Update;
                }
                ESC | CTRL_G => {
                    self.clear();
                    return Action::Update;
                }
                BS => {
                    if self.rom.pop().is_none() {
                        if let Some(s) = &mut self.reading {
                            if s.pop().is_none() {
                                self.clear()
                            }
                        }
                    }
                    if let (Some(s), Some((at, _))) = (&self.reading, self.okuri) {
                        if s.len() < at || (s.len() == at && self.rom.is_empty()) {
                            self.okuri = None;
                        }
                    }
                    return Action::Update;
                }
                ENTER => return self.finish(),
                _ if key < 0 => return Action::Notice("Enter confirm   Esc cancel"),
                _ => {}
            }
        }
        if !self.words.is_empty() {
            let n = self.words.len();
            match key {
                SPACE => self.index = (self.index + 1) % n,
                120 => self.index = (self.index + n - 1) % n, // x
                _ => return Action::Notice("Space next   Enter confirm"),
            }
            return Action::Update;
        }
        if key == SPACE && self.reading.is_some() {
            if self.okuri.is_some() && !self.rom.is_empty() && self.rom.pending() != "n" {
                return Action::Update;
            }
            let mut out = Kana::default();
            self.rom.flush(&mut out);
            let s = self.reading.as_mut().unwrap();
            s.push_str(&out.hira);
            return self.convert(lookup);
        }
        let Some(c) = char::from_u32(key as u32) else {
            return Action::Pass;
        };
        if c == 'l' && !self.pending() {
            self.kana = false;
            return Action::Update;
        }
        if c == 'q' && !self.pending() {
            self.kata = !self.kata;
            return Action::Update;
        }
        if c.is_ascii_uppercase() {
            if let Some(s) = &mut self.reading {
                if self.okuri.is_none() && (self.rom.is_empty() || self.rom.pending() == "n") {
                    let mut tail = Kana::default();
                    self.rom.flush(&mut tail);
                    s.push_str(&tail.hira);
                    if !s.is_empty() {
                        self.okuri = Some((s.len(), c.to_ascii_lowercase()));
                    }
                }
            } else {
                self.reading = Some(String::new());
            }
        }
        let mut out = Kana::default();
        let literal = self.rom.feed(c.to_ascii_lowercase(), &mut out);
        if let Some(s) = &mut self.reading {
            if s.len() + out.hira.len() + literal.map_or(0, char::len_utf8) > 192 {
                return Action::Notice("Reading too long");
            }
            s.push_str(&out.hira);
            if let Some(c) = literal {
                s.push(c)
            }
            if self.okuri.is_some() && !out.hira.is_empty() && self.rom.is_empty() {
                return self.convert(lookup);
            }
            return Action::Update;
        }
        let mut s = if self.kata { out.kata } else { out.hira };
        if let Some(c) = literal {
            s.push(c)
        }
        if s.is_empty() {
            Action::Update
        } else {
            Action::Insert(s)
        }
    }
}

// Each page starts with a whole row. Seek the last page whose first key
// does not exceed the reading, then scan just that page.
pub(super) fn search(
    key: &str,
    count: usize,
    mut read: impl FnMut(usize, &mut [u8]) -> bool,
) -> Result<Vec<String>, &'static str> {
    let mut buf = alloc::vec![0u8;4096];
    let bad = "Invalid zcode.skk";
    let (mut lo, mut hi) = (0, count);
    while lo < hi {
        let mid = (lo + hi) / 2;
        if !read(mid, &mut buf) {
            return Err(bad);
        }
        let page = core::str::from_utf8(&buf)
            .map_err(|_| bad)?
            .trim_end_matches('\0');
        let first = page.split_once('\t').ok_or(bad)?.0;
        if key < first {
            hi = mid;
            continue;
        }
        for line in page.lines() {
            let (reading, list) = line.split_once('\t').ok_or(bad)?;
            if reading == key {
                return Ok(list
                    .split('\t')
                    .filter(|s| !s.is_empty() && s.len() <= 96 && !s.chars().any(char::is_control))
                    .take(32)
                    .map(String::from)
                    .collect());
            }
            if reading > key {
                return Ok(Vec::new());
            }
        }
        lo = mid + 1;
    }
    Ok(Vec::new())
}

#[cfg(test)]
mod tests {
    use super::*;
    fn lookup(key: &str) -> Result<Vec<String>, &'static str> {
        let pages = [
            "あ\t亜\n",
            "にほん\t日本\t二本\nにほんご\t日本語\n",
            "わ\t和\n",
        ];
        search(key, pages.len(), |i, b| {
            b.fill(0);
            b[..pages[i].len()].copy_from_slice(pages[i].as_bytes());
            true
        })
    }
    #[test]
    fn pages() {
        assert_eq!(lookup("あ").unwrap(), ["亜"]);
        assert_eq!(lookup("わ").unwrap(), ["和"]);
        assert!(lookup("み").unwrap().is_empty());
        assert!(search("x", 1, |_, _| false).is_err());
    }
    #[test]
    fn q_switches_kana_only_in_japanese_input() {
        let mut ime = Ime::default();
        assert!(matches!(ime.feed('q' as i32, lookup), Action::Pass));
        ime.feed(CTRL_J, lookup);
        for (label, expected) in [("KATA", "カナ"), ("HIRA", "かな")] {
            assert!(matches!(ime.feed('q' as i32, lookup), Action::Update));
            assert_eq!(ime.label(), label);
            let mut text = String::new();
            for c in "kana".chars() {
                if let Action::Insert(s) = ime.feed(c as i32, lookup) {
                    text.push_str(&s);
                }
            }
            assert_eq!(text, expected);
            assert!(!ime.pending());
        }
    }
    #[test]
    fn mode_and_submit() {
        let mut ime = Ime::default();
        ime.feed(CTRL_J, lookup);
        ime.feed('q' as i32, lookup);
        ime.feed(CTRL_J, lookup);
        assert_eq!(ime.label(), "HIRA");
        for c in "Nihongo".chars() {
            ime.feed(c as i32, lookup);
        }
        ime.feed(SPACE, lookup);
        assert!(matches!(ime.feed(CTRL_J, lookup), Action::Update));
        assert!(matches!(ime.feed(ENTER, lookup), Action::Insert(s) if s == "日本語"));
        assert!(matches!(ime.feed(ENTER, lookup), Action::Pass));
        ime.feed('l' as i32, lookup);
        assert!(matches!(ime.feed('j' as i32, lookup), Action::Pass));
    }
    #[test]
    fn convert() {
        let mut ime = Ime::default();
        assert!(matches!(ime.feed(97, lookup), Action::Pass));
        ime.feed(CTRL_J, lookup);
        assert_eq!(ime.label(), "HIRA");
        for c in "Nihon ".chars() {
            ime.feed(c as i32, lookup);
        }
        assert_eq!(ime.display(), "1/2  日本");
        ime.feed(SPACE, lookup);
        assert!(matches!(ime.feed(ENTER,lookup),Action::Insert(s) if s=="二本"));
        assert!(!ime.pending());
        for c in "Nihongo ".chars() {
            ime.feed(c as i32, lookup);
        }
        ime.feed(ESC, lookup);
        assert_eq!(ime.display(), "> にほんご");
        ime.feed(CTRL_G, lookup);
        assert!(!ime.pending());
        ime.feed('q' as i32, lookup);
        assert!(matches!(ime.feed('a' as i32,lookup),Action::Insert(s) if s=="ア"));
        ime.feed('l' as i32, lookup);
        assert_eq!(ime.label(), "");
    }
    #[test]
    fn okuri() {
        fn stems(key: &str) -> Result<Vec<String>, &'static str> {
            Ok(match key {
                "ねむi" => vec!["眠".into()],
                "さむi" => vec!["寒".into()],
                "かk" => vec!["書".into(), "描".into()],
                "よm" => vec!["読".into()],
                _ => Vec::new(),
            })
        }
        let mut ime = Ime::default();
        ime.feed(CTRL_J, stems);
        for (keys, expected) in [("NemuI", "眠い"), ("SamuI", "寒い"), ("YoMu", "読む"),
                                 ("KaKu ", "描く"), ("KaKu x", "書く"), ("AruI", "あるい")] {
            for ch in keys.chars() { ime.feed(ch as i32, stems); }
            if keys != "AruI" { assert!(ime.display().ends_with(expected)); }
            assert!(matches!(ime.feed(ENTER, stems), Action::Insert(s) if s == expected));
        }
        for ch in "KaK".chars() { ime.feed(ch as i32, stems); }
        assert_eq!(ime.display(), "> か*k");
        ime.feed(BS, stems);
        assert_eq!(ime.display(), "> か");
        for ch in "Ku".chars() { ime.feed(ch as i32, stems); }
        ime.feed(ESC, stems);
        assert_eq!(ime.display(), "> か*く");
        ime.feed(BS, stems);
        assert_eq!(ime.display(), "> か");
        ime.feed(ESC, stems);
        assert!(!ime.pending());
    }
    #[test]
    fn missing_dict_preserves_reading() {
        let mut ime = Ime::default();
        ime.feed(CTRL_J, lookup);
        ime.feed('A' as i32, lookup);
        assert!(matches!(
            ime.feed(SPACE, |_| Err("missing")),
            Action::Notice("missing")
        ));
        assert!(matches!(ime.feed(ENTER,lookup),Action::Insert(s) if s=="あ"));
    }
}
