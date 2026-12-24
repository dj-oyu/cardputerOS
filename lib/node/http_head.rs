include!("http_lines.rs");

#[repr(C)]
pub struct Span {
    start: u16,
    len: u16,
}

// One complete head in a socket read. Return the number of spans written.
// The first span's length is the end offset, followed by the start line and
// alternating name/value ranges. Zero selects incremental parsing. Field
// names, duplicate headers and framing are checked in the common JS path.
// Safety: src and out are disjoint and live for n bytes and cap spans.
#[no_mangle]
pub unsafe extern "C" fn cz_http_head(src: *const u8, n: usize, out: *mut Span, cap: usize) -> usize {
    let bytes = core::slice::from_raw_parts(src, n.min(16384));
    let ranges = core::slice::from_raw_parts_mut(out, cap);
    let mut pos = 0;
    let mut count = 1;
    while let Some((len, used)) = peek_line_len(&bytes[pos..]) {
        if used != len + 2 {
            return 0;
        }
        if len == 0 {
            if count < 2 {
                return 0;
            }
            ranges[0] = Span { start: 0, len: (pos + used) as u16 };
            return count;
        }
        let line = &bytes[pos..pos + len];
        if count + 2 > cap || line.iter().any(|&c| c != b'\t' && !(32..=126).contains(&c)) {
            return 0;
        }
        let mut start = 0;
        let mut end = len;
        if pos != 0 {
            let Some(colon) = line.iter().position(|&c| c == b':') else { return 0 };
            ranges[count] = Span { start: pos as u16, len: colon as u16 };
            count += 1;
            start = colon + 1;
            while start < end && matches!(line[start], b' ' | b'\t') { start += 1; }
            while start < end && matches!(line[end - 1], b' ' | b'\t') { end -= 1; }
        }
        ranges[count] = Span { start: (pos + start) as u16, len: (end - start) as u16 };
        count += 1;
        pos += used;
    }
    0
}
