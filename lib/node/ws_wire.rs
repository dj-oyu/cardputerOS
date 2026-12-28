/// Write an RFC 6455 frame header (2 / 4 / 10 bytes plus the optional 4-byte mask key) into a
/// caller-owned **stack** array; returns how many bytes were written. **0 heap allocations.**
pub fn encode_frame_header(
    out: &mut [u8; 14],
    fin: bool,
    opcode: u8,
    payload_len: usize,
    mask_key: Option<[u8; 4]>,
) -> usize {
    let masked = mask_key.is_some();
    out[0] = if fin { 0x80 } else { 0x00 } | (opcode & 0x0F);
    let mut n = 2usize;
    if payload_len < 126 {
        out[1] = (payload_len as u8) | if masked { 0x80 } else { 0x00 };
    } else if payload_len <= u16::MAX as usize {
        out[1] = 126 | if masked { 0x80 } else { 0x00 };
        out[2..4].copy_from_slice(&(payload_len as u16).to_be_bytes());
        n = 4;
    } else {
        out[1] = 127 | if masked { 0x80 } else { 0x00 };
        out[2..10].copy_from_slice(&(payload_len as u64).to_be_bytes());
        n = 10;
    }
    if let Some(key) = mask_key {
        // The mask key rides in the same stack write, so ONE write covers header + key.
        out[n..n + 4].copy_from_slice(&key);
        n += 4;
    }
    n
}

/// XOR a client payload with its 4-byte mask key IN PLACE (RFC 6455 §5.3). **0 heap allocations.**
pub fn apply_mask_in_place(buf: &mut [u8], mask_key: [u8; 4]) {
    #[allow(unused_mut)]
    let mut offset = 0usize;

    #[cfg(target_arch = "aarch64")]
    {
        use core::arch::aarch64::{vdupq_n_u32, veorq_u8, vld1q_u8, vreinterpretq_u8_u32, vst1q_u8};
        let n = buf.len();
        if n >= 16 {
            unsafe {
                let mask_v = vreinterpretq_u8_u32(vdupq_n_u32(u32::from_ne_bytes(mask_key)));
                let p = buf.as_mut_ptr();
                while offset + 64 <= n {
                    let v0 = vld1q_u8(p.add(offset));
                    let v1 = vld1q_u8(p.add(offset + 16));
                    let v2 = vld1q_u8(p.add(offset + 32));
                    let v3 = vld1q_u8(p.add(offset + 48));
                    vst1q_u8(p.add(offset), veorq_u8(v0, mask_v));
                    vst1q_u8(p.add(offset + 16), veorq_u8(v1, mask_v));
                    vst1q_u8(p.add(offset + 32), veorq_u8(v2, mask_v));
                    vst1q_u8(p.add(offset + 48), veorq_u8(v3, mask_v));
                    offset += 64;
                }
                while offset + 16 <= n {
                    let v = vld1q_u8(p.add(offset));
                    vst1q_u8(p.add(offset), veorq_u8(v, mask_v));
                    offset += 16;
                }
            }
        }
    }

    // 4-byte chunks keep the hot loop branch-free on non-aarch64 and <16B tails.
    let mut chunks = buf[offset..].chunks_exact_mut(4);
    for c in &mut chunks {
        c[0] ^= mask_key[0];
        c[1] ^= mask_key[1];
        c[2] ^= mask_key[2];
        c[3] ^= mask_key[3];
    }
    for (i, b) in chunks.into_remainder().iter_mut().enumerate() {
        *b ^= mask_key[i & 3];
    }
}
