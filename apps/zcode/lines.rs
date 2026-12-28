use alloc::vec::Vec;
use ropey::Rope;

// Only Markdown state lives outside Ropey. Each checkpoint describes the
// state before a group of lines. Edits invalidate the affected suffix.
const STRIDE: usize = 128;
#[derive(Default)]
pub(super) struct Fences(Vec<bool>);

impl Fences {
    pub fn invalidate(&mut self, row: usize) {
        self.0.truncate(row / STRIDE);
    }

    pub fn before(&mut self, text: &Rope, row: usize) -> bool {
        let block = self.0.len().min(row / STRIDE);
        let mut state = block > 0 && self.0[block - 1];
        let mut line = block * STRIDE;
        let start = text.line_to_byte(line);
        let end = text.line_to_byte(row);
        let mut ticks = 0;
        for (i, chunk) in text.byte_slice(start..end).chunks().enumerate() {
            super::checkpoint(i);
            for b in chunk.bytes() {
                if b == b'\n' {
                    line += 1;
                    if line % STRIDE == 0 {
                        self.0.push(state);
                    }
                    ticks = 0;
                } else if ticks < 3 && b == 0x60 {
                    ticks += 1;
                    if ticks == 3 {
                        state = !state;
                    }
                } else {
                    ticks = 4;
                }
            }
        }
        state
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn invalidates_fences_across_chunks() {
        let mut rope = Rope::from_str(&format!(
            "{}\n\x60\x60\x60js\n{}\x60\x60\x60\n",
            "a".repeat(2000),
            "x\n".repeat(400)
        ));
        let mut cache = Fences::default();
        assert!(cache.before(&rope, 390));
        assert!(!cache.before(&rope, 403));
        assert!(cache.before(&rope, 128));
        rope.remove(2001..2002);
        cache.invalidate(1);
        assert!(!cache.before(&rope, 390));
        assert!(cache.before(&rope, 403));
    }
}
