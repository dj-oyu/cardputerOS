/// Index of the first `\n` at or after `start`, or `None`. ARMv8.0 NEON (32B interleaved, then
/// 16B) on aarch64; identical-semantics SWAR words elsewhere; scalar tail keeps exact parity.
fn scan_newline(bytes: &[u8], start: usize) -> Option<usize> {
    let n = bytes.len();
    if start >= n {
        return None;
    }
    #[cfg(target_arch = "aarch64")]
    {
        use core::arch::aarch64::{
            vbslq_u8, vceqq_u8, vdupq_n_u8, vld1q_u8, vminvq_u8, vmaxvq_u8,
        };
        let lanes: [u8; 16] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15];
        let mut i = start;
        unsafe {
            let p = bytes.as_ptr();
            let lane_v = vld1q_u8(lanes.as_ptr());
            let nl_v = vdupq_n_u8(b'\n');
            let all_ones = vdupq_n_u8(u8::MAX);
            while i + 32 <= n {
                // Two independent loads back-to-back hide the A53 Load-to-Use stall.
                let v0 = vld1q_u8(p.add(i));
                let v1 = vld1q_u8(p.add(i + 16));
                let hit0 = vceqq_u8(v0, nl_v);
                let hit1 = vceqq_u8(v1, nl_v);
                if vmaxvq_u8(hit0) == 0 && vmaxvq_u8(hit1) == 0 {
                    i += 32;
                    continue;
                }
                if vmaxvq_u8(hit0) != 0 {
                    return Some(i + vminvq_u8(vbslq_u8(hit0, lane_v, all_ones)) as usize);
                }
                return Some(i + 16 + vminvq_u8(vbslq_u8(hit1, lane_v, all_ones)) as usize);
            }
            while i + 16 <= n {
                let v = vld1q_u8(p.add(i));
                let hit = vceqq_u8(v, nl_v);
                if vmaxvq_u8(hit) != 0 {
                    return Some(i + vminvq_u8(vbslq_u8(hit, lane_v, all_ones)) as usize);
                }
                i += 16;
            }
        }
        while i < n {
            if bytes[i] == b'\n' {
                return Some(i);
            }
            i += 1;
        }
        None
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        const ONES: u64 = 0x0101010101010101;
        const HIGH: u64 = 0x8080808080808080;
        #[inline]
        fn swar_eq(w: u64, v: u8) -> u64 {
            let x = w ^ (ONES * u64::from(v));
            x.wrapping_sub(ONES) & !x & HIGH
        }
        #[inline]
        fn load8(b: &[u8], i: usize) -> u64 {
            // SAFETY: read_unaligned handles any alignment; callers guarantee len - i >= 8.
            unsafe { core::ptr::read_unaligned(b.as_ptr().add(i) as *const u64) }
        }
        let mut i = start;
        while i + 16 <= n {
            let w0 = load8(bytes, i);
            let w1 = load8(bytes, i + 8);
            let m0 = swar_eq(w0, b'\n');
            let m1 = swar_eq(w1, b'\n');
            if (m0 | m1) == 0 {
                i += 16;
                continue;
            }
            if m0 != 0 {
                return Some(i + (m0.trailing_zeros() / 8) as usize);
            }
            return Some(i + 8 + (m1.trailing_zeros() / 8) as usize);
        }
        while i + 8 <= n {
            let m = swar_eq(load8(bytes, i), b'\n');
            if m != 0 {
                return Some(i + (m.trailing_zeros() / 8) as usize);
            }
            i += 8;
        }
        while i < n {
            if bytes[i] == b'\n' {
                return Some(i);
            }
            i += 1;
        }
        None
    }
}

/// Inspect the next `\r\n` or `\n` terminated line at the front of the linear readable slice
/// without allocating. Returns `(content_len_without_cr, advance_len_including_lf)` when a full
/// line has arrived.
fn peek_line_len(contig: &[u8]) -> Option<(usize, usize)> {
    let nl = scan_newline(contig, 0)?;
    let content_len = if nl > 0 && contig[nl - 1] == b'\r' { nl - 1 } else { nl };
    Some((content_len, nl + 1))
}
