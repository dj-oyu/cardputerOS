#![no_std]

/// A JSON string body must stop at `"`, `\` or any control byte `< 0x20`.
const QUOTE: u8 = b'"';
const BACKSLASH: u8 = b'\\';

use core::arch::aarch64::{
    uint8x16_t, vbslq_u8, vceqq_u8, vcltq_u8, vdupq_n_u8, vld1q_u8, vmaxvq_u8, vminvq_u8, vorrq_u8,
};

// A UTF-8 parser must also stop before the first multibyte sequence.
// QuickJS narrow strings already contain Latin-1 code units.
#[inline(always)]
unsafe fn stop<const ASCII: bool>(v: uint8x16_t, ctrl: uint8x16_t) -> uint8x16_t {
    let low = vcltq_u8(v, ctrl);
    if ASCII { vorrq_u8(low, vcltq_u8(vdupq_n_u8(127), v)) } else { low }
}

fn neon_scan<const ASCII: bool>(bytes: &[u8], start: usize) -> usize {
    let n = bytes.len();
    // Lane index vector 0..15, used to recover the first hit lane without a movemask.
    let lanes: [u8; 16] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15];
    let mut i = start;
    unsafe {
        let p = bytes.as_ptr();
        let lane_v = vld1q_u8(lanes.as_ptr());
        let quote_v = vdupq_n_u8(QUOTE);
        let slash_v = vdupq_n_u8(BACKSLASH);
        let ctrl_v = vdupq_n_u8(0x20);
        let all_ones = vdupq_n_u8(u8::MAX);

        // Round 3 (A53 in-order 2-issue): TWO independent 16-byte loads issue back-to-back so the
        // second load hides the first one's 3-4 cycle Load-to-Use latency. The six compares per
        // 32 bytes feed two hit masks combined into ONE `vmaxvq_u8` reduce for the fast "32 clean
        // bytes" check; the rare hit path resolves vector 0 first, then vector 1 (+16), keeping
        // the exact first-matching-index contract of the old 16B loop. ARMv8.0 baseline intrinsics
        // only — no LSE, no RCpc, no SVE.
        while i + 32 <= n {
            let v0 = vld1q_u8(p.add(i));
            let v1 = vld1q_u8(p.add(i + 16));
            let hit0 = vorrq_u8(vorrq_u8(vceqq_u8(v0, quote_v), vceqq_u8(v0, slash_v)), stop::<ASCII>(v0, ctrl_v));
            let hit1 = vorrq_u8(vorrq_u8(vceqq_u8(v1, quote_v), vceqq_u8(v1, slash_v)), stop::<ASCII>(v1, ctrl_v));
            if vmaxvq_u8(vorrq_u8(hit0, hit1)) == 0 {
                i += 32;
                continue;
            }
            if vmaxvq_u8(hit0) != 0 {
                return i + vminvq_u8(vbslq_u8(hit0, lane_v, all_ones)) as usize;
            }
            return i + 16 + vminvq_u8(vbslq_u8(hit1, lane_v, all_ones)) as usize;
        }

        // 16-byte single-vector step for the remainder, then the scalar tail (< 16 bytes).
        while i + 16 <= n {
            let v = vld1q_u8(p.add(i));
            let hit = vorrq_u8(vorrq_u8(vceqq_u8(v, quote_v), vceqq_u8(v, slash_v)), stop::<ASCII>(v, ctrl_v));
            if vmaxvq_u8(hit) != 0 {
                return i + vminvq_u8(vbslq_u8(hit, lane_v, all_ones)) as usize;
            }
            i += 16;
        }
    }
    // Scalar tail (< 16 bytes).
    while i < n {
        let b = bytes[i];
        if (ASCII && b >= 128) || b == QUOTE || b == BACKSLASH || b < 0x20 {
            return i;
        }
        i += 1;
    }
    n
}

// Safety: p points to n readable bytes and remains live for this call.
#[no_mangle]
pub unsafe extern "C" fn cz_json_run(p: *const u8, n: usize, ascii: bool) -> usize {
    let bytes = core::slice::from_raw_parts(p, n);
    if ascii { neon_scan::<true>(bytes, 0) } else { neon_scan::<false>(bytes, 0) }
}
