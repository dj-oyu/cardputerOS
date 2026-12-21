use super::*;
use alloc::boxed::Box;

#[no_mangle]
pub extern "C" fn cz_skk_new() -> *mut Ime {
    let mut state = Ime::default();
    state.kana = true;
    Box::into_raw(Box::new(state))
}

#[no_mangle]
pub unsafe extern "C" fn cz_skk_drop(state: *mut Ime) {
    drop(Box::from_raw(state));
}

// The caller owns both buffers for this synchronous call. No pointers
// into a context survive cancellation or a focus switch.
#[no_mangle]
pub unsafe extern "C" fn cz_skk_feed(
    state: *mut Ime,
    key: i32,
    commit: *mut u8,
    display: *mut u8,
    cap: usize,
) -> i32 {
    let ime = &mut *state;
    let action = if key == ENTER && !ime.pending() {
        Action::Pass
    } else {
        ime.feed(key, lookup)
    };
    let mut result = 0;
    let mut hint = String::new();
    match action {
        Action::Pass => result = -1,
        Action::Notice(msg) => hint.push_str(msg),
        Action::Insert(s) if s.len() < cap => {
            core::ptr::copy_nonoverlapping(s.as_ptr(), commit, s.len());
            result = s.len() as i32;
        }
        Action::Insert(_) => hint.push_str("Text too long"),
        Action::Update => {}
    }
    if hint.is_empty() && ime.pending() {
        hint = ime.display();
    }
    let mut label = String::from(ime.label());
    if !hint.is_empty() {
        label.push_str("  ");
        label.push_str(&hint);
    }
    let n = label.floor_char_boundary(cap - 1);
    core::ptr::copy_nonoverlapping(label.as_ptr(), display, n);
    *display.add(n) = 0;
    result
}
