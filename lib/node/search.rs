use memchr::memmem::{Finder, FinderRev};

unsafe extern "C" {
    fn cz_yield();
}

// Safety: both input spans remain readable for the synchronous call. The
// owning VM runs no JS while yielded. The caller checks 0 < m <= n.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn cz_node_search(
    data: *const u8, n: usize, key: *const u8, m: usize, forward: bool, wide: bool,
) -> usize {
    let bytes = core::slice::from_raw_parts(data, n);
    let needle = core::slice::from_raw_parts(key, m);
    // Partition candidate starts, keeping m-1 bytes of overlap in the
    // borrowed windows. Avoid re-scanning huge needles every 64 KiB.
    let step = m.max(65536);
    let mut lo = 0;
    let mut hi = n - m + 1;
    if forward {
        let finder = Finder::new(needle);
        while lo < hi {
            let stop = (lo + step).min(hi);
            while let Some(i) = finder.find(&bytes[lo..stop + m - 1]) {
                let at = lo + i;
                if !wide || at % 2 == 0 {
                    return at;
                }
                lo = at + 1;
            }
            lo = stop;
            if lo < hi {
                cz_yield();
            }
        }
    } else {
        let finder = FinderRev::new(needle);
        while hi > 0 {
            let stop = hi.saturating_sub(step);
            while let Some(i) = finder.rfind(&bytes[stop..hi + m - 1]) {
                let at = stop + i;
                if !wide || at % 2 == 0 {
                    return at;
                }
                hi = at;
            }
            hi = stop;
            if hi > 0 {
                cz_yield();
            }
        }
    }
    usize::MAX
}
