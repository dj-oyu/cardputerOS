//! Editor chrome uses the shared ShapoGFX screen. No private surface or
//! present call: layout and widgets compose into the same RGB565 frame.
use super::*;
use core::ffi::c_void;

extern "C" {
    fn cz_shapo_screen() -> *mut c_void;
    fn cz_shapo_fill_rect(s: *mut c_void, x: i32, y: i32, w: i32, h: i32, c: u16, alpha: i32);
    fn cz_shapo_fill_round_rect(
        s: *mut c_void,
        x: i32,
        y: i32,
        w: i32,
        h: i32,
        r: i32,
        c: u16,
        alpha: i32,
    );
    fn cz_shapo_fill_circle(s: *mut c_void, x: i32, y: i32, r: i32, c: u16, alpha: i32);
}

pub(super) struct Ui(*mut c_void);

impl Ui {
    pub fn screen() -> Self {
        Self(unsafe { cz_shapo_screen() })
    }
    pub fn rect(&self, x: i32, y: i32, w: i32, h: i32, c: u16) {
        if self.0.is_null() {
            fill(x, y, w, h, c);
        } else {
            unsafe { cz_shapo_fill_rect(self.0, x, y, w, h, c, 255) }
        }
    }
    pub fn rounded(&self, x: i32, y: i32, w: i32, h: i32, r: i32, c: u16) {
        if self.0.is_null() {
            fill(x, y, w, h, c);
        } else {
            unsafe { cz_shapo_fill_round_rect(self.0, x, y, w, h, r, c, 255) }
        }
    }
    #[cfg(inlays)]
    pub fn shadow(&self, x: i32, y: i32, w: i32) {
        if !self.0.is_null() {
            unsafe {
                cz_shapo_fill_round_rect(self.0, x - 1, y + 2, w + 2, 25, 7, 0x0022, 95);
                cz_shapo_fill_round_rect(self.0, x, y + 2, w, 24, 6, 0x0022, 120);
            }
        }
    }
    pub fn dot(&self, x: i32, y: i32, c: u16) {
        if self.0.is_null() {
            fill(x - 2, y - 2, 4, 4, c);
        } else {
            unsafe { cz_shapo_fill_circle(self.0, x, y, 2, c, 255) }
        }
    }
    pub fn label(&self, x: i32, y: i32, s: &str, fg: u16, bg: u16) {
        text(x, y, s, fg, bg, true);
    }
    #[cfg(typescript)]
    pub fn panel(&self, x: i32, y: i32, w: i32, h: i32, title: &str, count: &str) {
        self.rounded(x, y, w, h, 5, 0x5390);
        self.rounded(x + 1, y + 1, w - 2, h - 2, 4, ACTIVE);
        self.label(x + 8, y + 4, title, BLUE, ACTIVE);
        self.label(x + w - 42, y + 4, count, DIM, ACTIVE);
    }
}
