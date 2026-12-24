//! TinyGL sketches: `.c` files are checked, run and completed on the device
//! by lib/tgl. A report belongs to the text that produced it.
use super::*;
use core::ffi::{c_char, CStr};

#[repr(C)]
struct Fault {
    line: i32,
    col: i32,
    msg: [u8; 120],
}

extern "C" {
    fn cz_zcode_sketch(
        path: *const c_char,
        src: *const u8,
        len: usize,
        run: i32,
        err: *mut Fault,
    ) -> i32;
    fn cz_zcode_sketch_decl(name: *const u8, n: usize, glsl: i32) -> *const c_char;
    fn cz_zcode_sketch_complete(word: *const u8, n: usize, glsl: i32) -> *const c_char;
    fn cz_zcode_sketch_kind() -> i32;
}

pub(super) fn is_c(path: &str) -> bool {
    path.rsplit_once('.')
        .is_some_and(|(_, ext)| ext.eq_ignore_ascii_case("c"))
}

const STARTER: &str = "#include <GL/gl.h>

void setup(void)
{
    glEnable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    gluPerspective(45, (float)tglWidth() / tglHeight(), 0.5, 20);
    glMatrixMode(GL_MODELVIEW);
}

void draw(float t)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0, 0, -4);
    glRotatef(t * 60, 0, 1, 0);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0.3, 0.3); glVertex3f(-1, -1, 0);
    glColor3f(0.3, 1, 0.4); glVertex3f(1, -1, 0);
    glColor3f(0.4, 0.5, 1); glVertex3f(0, 1, 0);
    glEnd();
}
";

const SHADER: &str = "#include <tgl.h>

int s;

void setup(void)
{
    s = tglFragmentShader(R\"(
void mainImage(out vec4 color, in vec2 at)
{
    vec2 p = (at - 0.5 * iResolution.xy) / iResolution.y;
    float ring = 0.01 / abs(length(p) - 0.3);
    color = vec4(ring * (0.6 + 0.4 * cos(iTime + 4.0 * p.x
                 + vec3(0.0, 2.0, 4.0))), 1.0);
}
)\");
}

void draw(float t)
{
    tglShader(s, 0, 0);
}
";

/// An error of the current text, or the declaration under the cursor.
#[derive(Default)]
pub(super) struct Report {
    message: String,
    text: Option<Rope>,
    span: Option<core::ops::Range<usize>>,
}

fn word_byte(b: u8) -> bool {
    b.is_ascii_alphanumeric() || b == b'_'
}

/// The identifier around `at`; `whole` also takes the part after the cursor.
fn word(d: &Doc, whole: bool) -> (usize, String) {
    let mut from = d.at;
    let mut to = d.at;
    while from > 0 && d.at - from < 64 && word_byte(d.text.byte(from - 1)) {
        from -= 1;
    }
    while whole && to < d.text.len_bytes() && to - d.at < 64 && word_byte(d.text.byte(to)) {
        to += 1;
    }
    (from, d.text.byte_slice(from..to).chunks().collect())
}

/// Is the cursor in a shader's text, between R"( and )"?
fn glsl(d: &Doc) -> bool {
    let mut last = [0u8; 2];
    let mut inside = false;
    for b in d.text.byte_slice(..d.at).bytes() {
        if !inside && last == [b'R', b'"'] && b == b'(' {
            inside = true;
        } else if inside && last[1] == b')' && b == b'"' {
            inside = false;
        }
        last = [last[1], b];
    }
    inside
}

impl Report {
    /// The line for the panel, and the span to underline.
    pub fn show(&self, d: &Doc) -> Option<(&str, Option<core::ops::Range<usize>>)> {
        let current = self.text.as_ref()?.is_instance(&d.text);
        current.then(|| (self.message.as_str(), self.span.clone()))
    }
    /// A declaration stays until the next key, an error until the next edit.
    pub fn key(&mut self) {
        if self.span.is_none() {
            self.text = None;
        }
    }
    fn fault(&mut self, d: &mut Doc, f: &Fault) {
        let msg = CStr::from_bytes_until_nul(&f.msg)
            .ok()
            .and_then(|s| s.to_str().ok())
            .unwrap_or("error");
        self.message.clear();
        let _ = write!(self.message, "GL {}:{} {}", f.line, f.col, msg);
        self.text = Some(d.text.clone());
        self.span = None;
        if f.line > 0 {
            let row = (f.line as usize - 1).min(d.text.len_lines() - 1);
            let end = d.line_end(row);
            let mut from = (d.text.line_to_byte(row) + f.col.max(1) as usize - 1).min(end);
            // A run time error knows the line only.
            while f.col == 1 && from < end && matches!(d.text.byte(from), b' ' | b'\t') {
                from += 1;
            }
            from = d.text.char_to_byte(d.text.byte_to_char(from));
            let mut to = from;
            while to < end && word_byte(d.text.byte(to)) {
                to += 1;
            }
            if to == from && to < end {
                to = d.text.char_to_byte(d.text.byte_to_char(from) + 1);
            }
            self.span = Some(from..to);
            d.at = from;
            d.anchor = None;
        }
    }
    /// Check or run the text. Ok(true): HOME.
    pub fn start(&mut self, e: &mut Editor, path: &str, run: bool) -> Result<bool, &'static str> {
        self.text = None;
        if e.doc.text.len_bytes() == 0 {
            match unsafe { cz_zcode_sketch_kind() } {
                0 => e.put(STARTER),
                1 => e.put(SHADER),
                _ => return Err(""),
            };
            return Err("Starter sketch   F5 Run");
        }
        let src = source(e)?;
        let name = alloc::ffi::CString::new(path).map_err(|_| "Invalid path")?;
        let mut f = Fault { line: 0, col: 0, msg: [0; 120] };
        // The preview is modal: both borrows outlive it.
        match unsafe {
            cz_zcode_sketch(name.as_ptr(), src.as_ptr(), src.len() - 1, run as i32, &mut f)
        } {
            0 if run => Ok(false),
            0 => Err("No errors   F5 Run"),
            1 => {
                self.fault(&mut e.doc, &f);
                Ok(false)
            }
            _ => Ok(true),
        }
    }
    /// Show the declaration of the function under (or just before) the cursor.
    pub fn explain(&mut self, d: &Doc) -> &'static str {
        let (_, name) = word(d, true);
        let decl = unsafe { cz_zcode_sketch_decl(name.as_ptr(), name.len(), glsl(d) as i32) };
        if decl.is_null() {
            return "No TinyGL name here   ^Space List";
        }
        self.message.clear();
        // Declarations are ASCII literals of lib/tgl/api.c.
        let _ = write!(self.message, "? {}", unsafe { CStr::from_ptr(decl) }.to_str().unwrap_or(""));
        self.text = Some(d.text.clone());
        self.span = None;
        ""
    }
    pub fn complete(&mut self, e: &mut Editor) -> &'static str {
        let (from, start) = word(&e.doc, false);
        let name = unsafe { cz_zcode_sketch_complete(start.as_ptr(), start.len(), glsl(&e.doc) as i32) };
        if name.is_null() {
            return "";
        }
        let name = unsafe { CStr::from_ptr(name) }.to_str().unwrap_or("");
        e.doc.anchor = Some(from);
        if !e.put(name) {
            return "1 MiB limit";
        }
        self.explain(&e.doc);
        if self.message.contains('(') && !e.insert('(') {
            return "1 MiB limit";
        }
        self.text = Some(e.doc.text.clone());
        ""
    }
}
