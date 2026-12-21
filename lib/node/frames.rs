#![no_std]

// The socket adapter owns all allocation and reassembly.
const WS_MAX_FRAME: usize = 16 * 1024 * 1024;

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

struct InFrame {
    raw: [u8; 14],
    got: usize,
    need: usize,
    fin: bool,
    opcode: u8,
    masked: bool,
    len: usize,
}

impl InFrame {
    fn new() -> InFrame {
        InFrame {
            raw: [0u8; 14],
            got: 0,
            need: 2,
            fin: false,
            opcode: 0,
            masked: false,
            len: 0,
        }
    }

    /// Resolve a fully received header into fields. False when malformed or when an extended
    /// length needs more header bytes (`self.need > self.got` with `!self.decoded`).
    fn decode(&mut self) -> bool {
        let b0 = self.raw[0];
        let b1 = self.raw[1];
        self.fin = (b0 & 0x80) != 0;
        self.opcode = b0 & 0x0F;
        self.masked = (b1 & 0x80) != 0;
        // RFC 6455 §5.1: servers MUST NOT mask frames sent to a client. Reject immediately
        // before attempting any payload/mask read (and never touch uninitialized `raw` bytes).
        if self.masked || b0 & 0x70 != 0 || !matches!(self.opcode, 0..=2 | 8..=10) {
            return false;
        }
        let low = b1 & 0x7F;
        // RFC 6455 §5.5: control frames (opcode >= 0x8) MUST NOT be fragmented and MUST have <=125B payload.
        if (self.opcode & 0x08) != 0 && (!self.fin || low >= 126) {
            return false;
        }
        let _base = if low < 126 {
            self.len = low as usize;
            2
        } else if low == 126 {
            if self.got < 4 {
                // Extended 16-bit length: grow the header window and keep accumulating (NOT an error).
                self.need = 4;
                return false;
            }
            self.len = u16::from_be_bytes([self.raw[2], self.raw[3]]) as usize;
            if self.len < 126 { return false; }
            4
        } else {
            if self.got < 10 {
                // Extended 64-bit length: grow to 10 header bytes and keep accumulating.
                self.need = 10;
                return false;
            }
            let wide = u64::from_be_bytes([
                self.raw[2],
                self.raw[3],
                self.raw[4],
                self.raw[5],
                self.raw[6],
                self.raw[7],
                self.raw[8],
                self.raw[9],
            ]);
            if wide < 65536 || wide > WS_MAX_FRAME as u64 {
                return false;
            }
            self.len = wide as usize;
            10
        };
        self.need = _base;
        true
    }

}

// Safety: header and data point to 14 and len writable bytes respectively.
#[no_mangle]
pub unsafe extern "C" fn node_ws_header(header: *mut [u8; 14], opcode: u8, n: usize, key: u32) -> usize {
    encode_frame_header(&mut *header, true, opcode, n, Some(key.to_ne_bytes()))
}

#[no_mangle]
pub unsafe extern "C" fn node_ws_mask(data: *mut u8, len: usize, key: u32) {
    apply_mask_in_place(core::slice::from_raw_parts_mut(data, len), key.to_ne_bytes());
}

// The caller accumulates the 2, 4 or 10 header bytes in a fixed scratch area.
// A negative result requests more bytes. -1 means protocol error.
#[no_mangle]
pub unsafe extern "C" fn node_ws_decode(header: *const [u8; 14], got: usize) -> i32 {
    let mut frame = InFrame::new();
    frame.raw = *header;
    frame.got = got;
    if frame.decode() { frame.len as i32 }
    else if frame.need > got { -(frame.need as i32) }
    else { -1 }
}
