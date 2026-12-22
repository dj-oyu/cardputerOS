#![no_std]

mod json_neon;
use json_neon::neon_scan;

// Safety: p points to n readable bytes and remains live for this call.
#[no_mangle]
pub unsafe extern "C" fn cz_json_run(p: *const u8, n: usize, ascii: bool) -> usize {
    let bytes = core::slice::from_raw_parts(p, n);
    if ascii { neon_scan::<true>(bytes, 0) } else { neon_scan::<false>(bytes, 0) }
}
