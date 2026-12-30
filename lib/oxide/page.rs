//! The scripts of a page in the Web app (lib/web). An engine of its own for every page, with
//! lib/web/page.js and nothing of node: no files, no sockets. `web_js_host` (lib/web/js.c) is all
//! a page can call, and checks what it is given.
use crate::{Runtime, RuntimeConfig};
use alloc::{borrow::ToOwned, boxed::Box, collections::BTreeMap, collections::BTreeSet, collections::VecDeque, format, rc::Rc, string::String, vec::Vec};
use frontend::engine::api::core::compile::{ModuleCompileError, Parsed, ParsedKind, compile_module, front_compile_error};
use frontend::engine::api::image::{DebugInfoMode, install_dynamic_compiler, publish_script};
use oxide_core::host::{Host, Monotonic};
use oxide_core::vm::compile::{CompileError, CompileRequest, Compiler};
use oxide_core::vm::module::{ModuleHost, ModuleSource};
use oxide_core::{ErrorKind, Throw, Value};

unsafe extern "C" {
    fn web_js_host(op: i32, n: *const i32, s: *const u8, sn: usize, t: *const u8, tn: usize, out: *mut Reply);
    fn web_js_poll() -> i32;
    fn web_js_no_eval() -> bool;
    fn web_csp_eval(value: *const u8, n: usize) -> bool;
    fn web_js_body(n: *mut usize) -> *const u8;
    fn web_js_body_done();
    fn web_js_idle(ms: i32, event: *mut i32) -> i32;
    #[link_name = "web_js_ahead"]
    fn web_ahead_take(module: i32, name: *const u8, nn: usize, s: *const u8, sn: usize) -> *mut u8;
    #[link_name = "web_js_ahead_done"]
    fn web_ahead_done();
    fn oxide_memory(field: i32) -> usize;
    fn cz_time_us() -> u64;
    fn cz_wallclock_us() -> i64;
    #[link_name = "web_js_random"] // these: core 0 does it, wherever we are (lib/web/beside.c)
    fn cz_random_bytes(p: *mut u8, n: usize);
    #[link_name = "web_js_setting"]
    fn cz_setting_get_int(key: *const core::ffi::c_char, default: i32) -> i32;
    #[link_name = "web_js_hash_new"]
    fn oxide_hash_new(bits: i32, key: *const u8, n: usize) -> *mut u8;
    #[link_name = "web_js_hash_run"]
    fn oxide_hash_run(d: *mut u8, p: *const u8, n: usize, out: *mut u8) -> i32;
    #[link_name = "web_js_hash_drop"]
    fn oxide_hash_drop(d: *mut u8);
    fn web_prof_begin() -> u64;
    fn web_prof_end(what: i32, t0: u64);
    fn web_prof_gc(n: u32, us: u64);
}

/// lib/web/prof.c: what the time is spent on.
const PROF: i32 = 256; // 0 engine, 1 built-in scripts, 2 page.js, 3 compile, 4 run, 5 compile a module, 6 run one, 7 jobs, 8 turns
const PROF_SAY: i32 = 170;
fn timed<T>(what: i32, f: impl FnOnce() -> T) -> T {
    let t = unsafe { web_prof_begin() };
    let v = f();
    unsafe { web_prof_end(PROF + what, t) };
    v
}

#[repr(C)]
struct Reply {
    text: *const u8,
    len: usize,
    number: f64,
    kind: i32, // 0 number, 1 text, 2 null
}

struct Page;
impl Host for Page {
    fn now_ms(&mut self) -> f64 {
        unsafe { cz_wallclock_us() as f64 / 1000.0 }
    }
    // UTC minus local time, as in shell.rs
    fn local_tz_offset_minutes(&mut self, _utc_ms: f64) -> i32 {
        let east = unsafe { cz_setting_get_int(c"time.tz_offset_min".as_ptr(), 0) };
        if (-1440..=1440).contains(&east) { -east } else { 0 }
    }
    fn random_seed(&mut self) -> u64 {
        let mut b = [0u8; 8];
        unsafe { cz_random_bytes(b.as_mut_ptr(), 8) };
        u64::from_le_bytes(b) | 1
    }
    fn performance_now_ms(&mut self) -> f64 {
        unsafe { cz_time_us() as f64 / 1000.0 }
    }
    fn monotonic(&mut self) -> Monotonic {
        Monotonic::new(|| unsafe { cz_time_us() * 1000 })
    }
    fn interrupt(&mut self) -> bool {
        unsafe { web_js_poll() != 0 }
    }
}

// ---- modules: the engine asks for them by address, resolves and loads the graph itself ----
// Numbers shared with lib/web/js.c (what a page may ask for) and page.js (from NAME on, answered here).
const RESOLVE: i32 = 23;
const CANVAS: i32 = 24; // from here to PICTURE: what may come with bytes, blood/canvas.blood
const PICTURE: i32 = 29;
const WEBGL: i32 = 113; // from here to WEBGL_LAST: lib/web/gl.c, the same
const WEBGL_LAST: i32 = 118;
const BODY: i32 = 141; // lib/web/state.c: the body of the next request, bytes too
const LOAD: i32 = 102;
const FROM: i32 = 109;
const NAME: i32 = 200; // s: the address that the next classic script sees imports from
const BASE: i32 = 201; // s: the same for inline modules and handlers
const MAP: i32 = 202; // s: scope, newline, specifier; t: the address, "" for none
const RUN: i32 = 203; // the module s, or with n[1] = 1 the text t; answers the promise of its end
const LOST: i32 = 204; // whether the last RUN failed because a file could not be had
const FIND: i32 = 205; // the address of import s (n[1] = 1: JSON) in module t, or n[2] = 1: of s; "" if the engine has it or none
const IMPORTS: i32 = 184; // lib/web/load.c: what the text s imports
const WANT: i32 = 183; // ... and to load the module s early

/// The engine loads and links a graph by recursion on a stack of 1 MB.
const MAX_MODULES: usize = 1000;
/// Bytes of stack that loading may take: linking and running walk the same graph after it.
const DEEPEST: usize = 256 * 1024;
/// Ends the name of a JSON module: the same address without it is another module.
const JSON: &str = "\njson";

#[derive(Default)]
struct Modules {
    name: String,
    base: String,
    map: BTreeMap<String, Vec<(String, String)>>, // scope ("": all) -> specifiers, the longest first
    from: BTreeMap<String, String>,               // where a module really came from, if not its name
    inline: BTreeMap<String, String>,
    missing: BTreeSet<String>,
    known: BTreeSet<String>, // the engine has them, or has asked
    ahead: bool,             // loads.js has loaded what RUN runs
    count: usize,
    top: usize, // address of the stack where the thread began
    lost: bool,
    no_eval: bool, // the page's Content-Security-Policy: no code from text
    pass: bool,    // but the next one, which is not the page's doing
}

/// One page at a time, and one thread. The engine's hooks carry no data of ours.
static mut MODULES: *mut Modules = core::ptr::null_mut();
struct Loaded;
impl Loaded {
    fn new() -> Self {
        unsafe { MODULES = Box::into_raw(Box::default()) };
        Loaded
    }
}
impl Drop for Loaded {
    fn drop(&mut self) {
        unsafe {
            drop(Box::from_raw(MODULES));
            MODULES = core::ptr::null_mut();
        }
    }
}
/// Not to be kept across anything that runs scripts.
fn modules() -> &'static mut Modules {
    unsafe { &mut *MODULES }
}

fn ask(op: i32, s: &str, t: &str) -> Option<String> {
    ask_with(op, 0, s, t)
}
fn ask_with(op: i32, n: i32, s: &str, t: &str) -> Option<String> {
    let mut r = Reply { text: core::ptr::null(), len: 0, number: 0.0, kind: 0 };
    unsafe { web_js_host(op, [n, 0, 0].as_ptr(), s.as_ptr(), s.len(), t.as_ptr(), t.len(), &mut r) };
    (r.kind == 1).then(|| match r.len {
        0 => String::new(),
        n => String::from_utf8_lossy(unsafe { core::slice::from_raw_parts(r.text, n) }).into_owned(),
    })
}

fn has_scheme(s: &str) -> bool {
    s.split_once(':').is_some_and(|(a, _)| {
        a.starts_with(|c: char| c.is_ascii_alphabetic()) && a.chars().all(|c| c.is_ascii_alphanumeric() || "+-.".contains(c))
    })
}

fn refused(text: String) -> CompileError {
    CompileError::new(ErrorKind::Type, text)
}

/// "Resolve a module specifier" of the HTML standard, with the page's import maps.
fn normalize(_: &mut Compiler<'_>, referrer: &str, specifier: &str, with: &[(String, String)]) -> Result<String, CompileError> {
    resolve(referrer, specifier, with).map_err(refused)
}
fn resolve(referrer: &str, specifier: &str, with: &[(String, String)]) -> Result<String, String> {
    let m = modules();
    let tail = match with {
        [] => "",
        [(k, v)] if k == "type" && v == "json" => JSON,
        _ => return Err("Import attributes other than type: \"json\" are not supported".into()),
    };
    let referrer = referrer.strip_suffix(JSON).unwrap_or(referrer);
    let base = match m.from.get(referrer) {
        Some(from) => from.as_str(),
        None if has_scheme(referrer) && !m.inline.contains_key(referrer) => referrer,
        None => m.base.as_str(),
    };
    let url = if has_scheme(specifier) || ["/", "./", "../"].iter().any(|p| specifier.starts_with(p)) {
        ask(RESOLVE, specifier, base)
    } else {
        None
    };
    let key = url.as_deref().unwrap_or(specifier);
    let mut scopes: Vec<_> = m.map.iter().filter(|(s, _)| s.is_empty() || *s == base || (s.ends_with('/') && base.starts_with(s.as_str()))).collect();
    scopes.sort_by_key(|(s, _)| core::cmp::Reverse(s.len()));
    for (from, to) in scopes.into_iter().flat_map(|(_, list)| list) {
        let rest = match key.strip_prefix(from.as_str()) {
            Some("") => "",
            Some(rest) if from.ends_with('/') => rest,
            _ => continue,
        };
        if to.is_empty() {
            return Err(format!("The import map leaves out {specifier}"));
        }
        if rest.is_empty() {
            return Ok(format!("{to}{tail}"));
        }
        return match ask(RESOLVE, rest, to) {
            Some(url) if url.starts_with(to.as_str()) => Ok(url + tail),
            _ => Err(format!("The import map leads {specifier} out of its place")),
        };
    }
    match url {
        Some(url) => Ok(url + tail),
        None => Err(format!("Cannot find the module {specifier}")),
    }
}

/// Where an import leads, unless the engine has it.
fn find(referrer: &str, specifier: &str, json: bool) -> Option<String> {
    let with = [("type".to_owned(), "json".to_owned())];
    let url = resolve(referrer, specifier, if json { &with } else { &[] }).ok().filter(|url| !modules().known.contains(url))?;
    Some(url.strip_suffix(JSON).map_or(url.clone(), |url| url.to_owned()))
}

/// ahead.inc calls this on a worker core, where only memory works. The tree lives in the memory of that job.
#[unsafe(no_mangle)]
unsafe extern "C" fn oxide_ahead(module: i32, name: *const u8, nn: usize, s: *const u8, sn: usize) -> *mut Parsed {
    let (name, source) = unsafe { (core::slice::from_raw_parts(name, nn), core::slice::from_raw_parts(s, sn)) };
    let kind = if module != 0 { ParsedKind::Module } else { ParsedKind::Script };
    match core::str::from_utf8(name).ok().and_then(|name| Parsed::new(kind, name, source, DebugInfoMode::SharedSource).ok()) {
        Some(tree) => Box::into_raw(Box::new(tree)),
        None => core::ptr::null_mut(), // the page's thread finds the same error, and tells it
    }
}
/// What `f` makes of the tree that a worker made of this text, if there is one.
fn ahead<T>(module: bool, name: &str, source: &[u8], f: impl FnOnce(&mut Parsed) -> T) -> Option<T> {
    let tree = unsafe { web_ahead_take(module as i32, name.as_ptr(), name.len(), source.as_ptr(), source.len()) }.cast::<Parsed>();
    if tree.is_null() {
        return None;
    }
    let v = f(unsafe { &mut *tree });
    unsafe {
        drop(Box::from_raw(tree));
        web_ahead_done();
    }
    Some(v)
}

fn load_module(compiler: &mut Compiler<'_>, name: &str, _: &[(String, String)]) -> Result<ModuleSource, CompileError> {
    let m = modules();
    if unsafe { web_js_poll() } != 0 {
        return Err(refused("Stopped".into()));
    }
    let here = 0u8;
    if m.top.abs_diff(core::ptr::from_ref(&here).addr()) > DEEPEST {
        return Err(refused("The modules of the page are nested too deep".into()));
    }
    let (url, json) = name.strip_suffix(JSON).map_or((name, false), |url| (url, true));
    let (source, at) = if let Some(source) = m.inline.get_mut(name) {
        (core::mem::take(source), m.base.clone())
    } else {
        if m.count == MAX_MODULES {
            return Err(refused("The page has too many modules".into()));
        }
        m.count += 1;
        m.known.insert(name.to_owned());
        let source = if m.missing.contains(name) { None } else { ask_with(LOAD, if json { 2 } else { 1 }, url, "") };
        let Some(source) = source else {
            m.missing.insert(name.to_owned());
            m.lost = true;
            return Err(refused(format!("Cannot load the module {url}")));
        };
        (source, ask(FROM, "", "").unwrap_or_default())
    };
    if json {
        return Ok(ModuleSource::Json(source.encode_utf16().collect::<Vec<u16>>().into()));
    }
    if at != name {
        m.from.insert(name.to_owned(), at.clone());
    }
    if !m.ahead {
        // import() of a script: the engine asks for one file after the other, so all of these are begun now
        for line in ask(IMPORTS, &source, "").unwrap_or_default().lines().skip(1) {
            if let Some(url) = line.get(1..).and_then(|s| find(&at, s, line.starts_with('1'))) {
                unsafe {
                    let mut r = Reply { text: core::ptr::null(), len: 0, number: 0.0, kind: 0 };
                    web_js_host(WANT, [if line.starts_with('1') { 2 } else { 1 }, 1, 0].as_ptr(), url.as_ptr(), url.len(), url.as_ptr(), 0, &mut r);
                }
            }
        }
    }
    let source = source.strip_prefix('\u{feff}').unwrap_or(&source).as_bytes();
    let (mut module, _) = timed(5, || match ahead(true, name, source, |tree| tree.module(compiler)) {
        Some(made) => made,
        // All at once is faster than function by function; what is wrong with a text, compile_module() tells.
        None => match Parsed::new(ParsedKind::Module, name, source, DebugInfoMode::SharedSource) {
            Ok(mut tree) => tree.module(compiler),
            Err(_) => compile_module(compiler, name, source, DebugInfoMode::SharedSource),
        },
    }).map_err(|e| match e {
        ModuleCompileError::Front(e) => front_compile_error(&e, source, url),
        ModuleCompileError::Core(e) => e,
    })?;
    if let ModuleSource::Compiled { function, import_meta, .. } = &mut module {
        compiler.hold(Value::object(*function));
        let text = compiler.heap_mut().alloc_string(&at).map_err(|_| refused("Out of memory".into()))?;
        compiler.hold(Value::string(text));
        import_meta.push(("url".into(), Value::string(text)));
        // import.meta.resolve(specifier), by the same rules as `import`
        let name = name.to_owned();
        let f = compiler.new_host_function("resolve", 1, false, &[], Rc::new(move |cx, call| {
            let v = call.arg(cx, 0);
            let specifier = cx.string_lossy(v).unwrap_or_default();
            match resolve(&name, &specifier, &[]) {
                Ok(url) => cx.new_string(&url).map_err(|_| Throw(Value::UNDEFINED)),
                Err(why) => Err(Throw(cx.new_error(ErrorKind::Type, &why).unwrap_or(Value::UNDEFINED))),
            }
        }));
        let f = f.map_err(|_| refused("Out of memory".into()))?;
        compiler.hold(Value::object(f));
        import_meta.push(("resolve".into(), Value::object(f)));
    }
    Ok(module)
}

/// Parts of the built-in scripts that apis.js compiles when a page first asks for them.
const SOURCE: i32 = 168;
static SOURCES: [&str; 5] = [include_str!("../web/intl.js"), include_str!(concat!(env!("OUT_DIR"), "/web-streams.js")),
                             include_str!("../web/ranges.js"), include_str!("../web/window.js"), include_str!("../web/sheets.js")];

/// The compiler of a page whose policy has no 'unsafe-eval': `eval()`, the constructors of functions and timers with a text
/// come here. Such a text cannot be told from one of ours, so ours are announced (`pass`): a part of the built-in scripts,
/// and `onclick="..."`, which is a matter of 'unsafe-inline'. A script's root gives its last value like that of `eval()`.
fn guarded_compiler(compiler: &mut Compiler<'_>, request: &CompileRequest<'_>) -> Result<oxide_core::ObjectId, CompileError> {
    if !core::mem::take(&mut modules().pass) {
        return Err(CompileError::new(ErrorKind::Eval, "The Content-Security-Policy of this page does not allow code from text ('unsafe-eval')"));
    }
    let text = String::from_utf16_lossy(request.source);
    Parsed::new(ParsedKind::Script, request.filename, text.as_bytes(), DebugInfoMode::Full)
        .map_err(|e| front_compile_error(&e, text.as_bytes(), request.filename))?
        .script(compiler)
        .map_err(|e| CompileError::new(ErrorKind::Internal, e))
}

/// 0: a policy of the page, answers whether it is the one that forbids; 1: the next text is not the page's; 2: is it forbidden?
const POLICY: i32 = 207;

/// What page.js asks of this file instead of the host. None: not one of these.
fn own(cx: &mut oxide_core::NativeCx<'_>, n: &[i32; 4], s: &mut [String; 2]) -> Option<Result<Value, Throw>> {
    let m = modules();
    let [s, t] = s;
    match n[0] {
        NAME => m.name = core::mem::take(s),
        BASE => m.base = core::mem::take(s),
        MAP => {
            let (scope, key) = s.split_once('\n').unwrap_or(("", s));
            let list = m.map.entry(scope.to_owned()).or_default();
            if !list.iter().any(|(k, _)| k == key) {
                list.push((key.to_owned(), core::mem::take(t)));
                list.sort_by_key(|(k, _)| core::cmp::Reverse(k.len()));
            }
        }
        FIND => {
            let url = if n[2] == 1 { (!m.known.contains(s.as_str())).then(|| core::mem::take(s)) } else { find(t, s, n[1] == 1) };
            return Some(cx.new_string(&url.unwrap_or_default()).map_err(|_| Throw(Value::UNDEFINED)));
        }
        PROF_SAY => {
            let gc = cx.heap().gc().stats;
            unsafe { web_prof_gc(gc.collections as u32, gc.total_pause.as_micros() as u64) };
            return None;
        }
        LOST => return Some(Ok(Value::int32(m.lost as i32))),
        SOURCE => {
            let text = SOURCES.get(n[1] as usize).copied().unwrap_or("");
            m.pass = m.no_eval;
            return Some(cx.new_string(text).map_err(|_| Throw(Value::UNDEFINED)));
        }
        POLICY => {
            let mut now = m.no_eval;
            match n[1] {
                0 => {
                    now = !m.no_eval && !unsafe { web_csp_eval(s.as_ptr(), s.len()) };
                    m.no_eval |= now;
                }
                1 => m.pass = m.no_eval,
                _ => {}
            }
            return Some(Ok(Value::int32(now as i32)));
        }
        RUN => {
            m.lost = false;
            if n[1] == 1 {
                m.inline.insert(s.clone(), core::mem::take(t));
            }
            m.ahead = true;
            let end = timed(6, || cx.run_module(s));
            modules().ahead = false;
            return Some(end);
        }
        _ => return None,
    }
    Some(Ok(Value::UNDEFINED))
}

/// The error: what the script threw, or why it does not compile.
fn eval_with(rt: &mut Runtime, src: &[u8], name: &str) -> Result<Value, Result<Value, String>> {
    let f = timed(3, || match ahead(false, name, src, |tree| tree.script(&mut rt.compiler())) {
        Some(made) => made,
        None => match Parsed::new(ParsedKind::Script, name, src, DebugInfoMode::SharedSource) {
            Ok(mut tree) => tree.script(&mut rt.compiler()),
            Err(_) => publish_script(rt, src, name, DebugInfoMode::SharedSource),
        },
    }).map_err(Err)?;
    timed(4, || rt.run_script(f)).map_err(|e| Ok(e.0))
}

/// A number for the scripts. A whole one has to be an integer in the engine, or all that is computed with it is slow.
fn whole(x: f64) -> Value {
    let i = x as i32;
    if f64::from(i) == x && (i != 0 || x.is_sign_positive()) { Value::int32(i) } else { Value::number(x) }
}

fn host_function(rt: &mut Runtime) -> Option<Value> {
    rt.native_cx()
        .new_host_function(
            "host",
            1,
            false,
            &[],
            Rc::new(|cx, call| {
                let mut n = [0i32; 4];
                let mut s: [String; 2] = Default::default();
                let count = call.argc();
                for (i, slot) in n.iter_mut().enumerate() {
                    if i < count {
                        *slot = call.arg(cx, i).as_f64().unwrap_or(0.0) as i32;
                    }
                }
                for (i, slot) in s.iter_mut().enumerate() {
                    if i + 4 < count {
                        let v = call.arg(cx, i + 4);
                        *slot = cx.string_lossy(v).unwrap_or_default();
                    }
                }
                if let Some(answer) = own(cx, &n, &mut s) {
                    return answer;
                }
                let mut r = Reply { text: core::ptr::null(), len: 0, number: 0.0, kind: 0 };
                unsafe { web_js_host(n[0], n[1..].as_ptr(), s[0].as_ptr(), s[0].len(), s[1].as_ptr(), s[1].len(), &mut r) };
                match r.kind {
                    0 => Ok(whole(r.number)),
                    1 if r.len == 0 => cx.new_string("").map_err(|_| Throw(Value::UNDEFINED)),
                    1 => {
                        let text = String::from_utf8_lossy(unsafe { core::slice::from_raw_parts(r.text, r.len) });
                        cx.new_string(&text).map_err(|_| Throw(Value::UNDEFINED))
                    }
                    _ => Ok(Value::NULL),
                }
            }),
        )
        .ok()
        .map(Value::object)
}

/// What the files shared with node need of the system: text and bytes, random bytes, hashes. Node's own
/// binding (io.rs) also has files and sockets, so a page gets this one instead.
fn bytes_function(rt: &mut Runtime) -> Option<Value> {
    fn fail(cx: &mut oxide_core::NativeCx<'_>) -> Throw {
        Throw(cx.new_error(ErrorKind::Type, "Expected bytes").unwrap_or(Value::UNDEFINED))
    }
    fn buffer(cx: &mut oxide_core::NativeCx<'_>, data: &[u8]) -> Result<Value, Throw> {
        let id = cx.new_array_buffer(data.len())?;
        if !data.is_empty() {
            cx.array_buffer_write(id, 0, data)?;
        }
        Ok(Value::object(id))
    }
    rt.native_cx()
        .new_host_function(
            "bytes",
            2,
            false,
            &[],
            Rc::new(|cx, call| {
                let op = call.arg(cx, 0).as_int32().unwrap_or(-1);
                let arg = call.arg(cx, 1);
                if op == 7 {
                    return crate::page_gl::quick(cx, &call, 1); // for webgl.js
                }
                if op == 0 {
                    let text = cx.string_lossy(arg).unwrap_or_default();
                    return buffer(cx, text.as_bytes());
                }
                if op == 5 {
                    // the body of the last answer to fetch()
                    let mut n = 0;
                    let p = unsafe { web_js_body(&mut n) };
                    let body = if n == 0 { &[][..] } else { unsafe { core::slice::from_raw_parts(p, n) } };
                    let made = buffer(cx, body);
                    unsafe { web_js_body_done() };
                    return made;
                }
                if op == 6 {
                    // An operation with bytes, or for some: (6, bytes, operation, a, b, c, text)
                    let mut a = [0i32; 4];
                    for (i, slot) in a.iter_mut().enumerate() {
                        *slot = call.arg(cx, i + 2).as_f64().unwrap_or(0.0) as i32;
                    }
                    if !(CANVAS..=PICTURE).contains(&a[0]) && !(WEBGL..=WEBGL_LAST).contains(&a[0]) && a[0] != BODY {
                        return Err(fail(cx));
                    }
                    let text = call.arg(cx, 6);
                    let text = if text.as_string().is_some() { cx.string_lossy(text).unwrap_or_default() } else { String::new() };
                    let bytes = match arg.as_object().and_then(|o| cx.typed_array_view(o)) {
                        Some((_, id, at, Some(n))) if n > 0 => match cx.array_buffer_bytes(id) {
                            Some(all) if at + n <= all.len() => &all[at..at + n],
                            _ => return Err(fail(cx)),
                        },
                        _ => &[][..],
                    };
                    let mut r = Reply { text: core::ptr::null(), len: 0, number: 0.0, kind: 0 };
                    unsafe { web_js_host(a[0], a[1..].as_ptr(), bytes.as_ptr(), bytes.len(), text.as_ptr(), text.len(), &mut r) };
                    return match r.kind {
                        1 if r.len > 0 => buffer(cx, unsafe { core::slice::from_raw_parts(r.text, r.len) }),
                        0 => Ok(whole(r.number)),
                        _ => Ok(Value::NULL),
                    };
                }
                let Some((_, id, at, Some(n))) = arg.as_object().and_then(|o| cx.typed_array_view(o)) else {
                    return Err(fail(cx));
                };
                if op == 3 {
                    let mut b = [0u8; 256];
                    for done in (0..n).step_by(b.len()) {
                        let part = &mut b[..(n - done).min(256)];
                        unsafe { cz_random_bytes(part.as_mut_ptr(), part.len()) };
                        cx.array_buffer_write(id, at + done, part)?;
                    }
                    return Ok(Value::UNDEFINED);
                }
                let bits = call.arg(cx, 2).as_int32().unwrap_or(0);
                let data = match cx.array_buffer_bytes(id) {
                    _ if n == 0 => &[][..],
                    Some(all) if at + n <= all.len() => &all[at..at + n],
                    _ => return Err(fail(cx)),
                };
                match op {
                    1 => {
                        let text = String::from_utf8_lossy(data).into_owned();
                        cx.new_string(&text).map_err(|_| Throw(Value::UNDEFINED))
                    }
                    2 => Ok(Value::bool(core::str::from_utf8(data).is_ok())),
                    4 => {
                        let mut out = [0u8; 64];
                        let d = unsafe { oxide_hash_new(bits, core::ptr::null(), 0) };
                        if d.is_null() {
                            return Err(fail(cx));
                        }
                        let len = unsafe {
                            oxide_hash_run(d, data.as_ptr(), data.len(), core::ptr::null_mut());
                            let len = oxide_hash_run(d, core::ptr::null(), 0, out.as_mut_ptr());
                            oxide_hash_drop(d);
                            len
                        };
                        buffer(cx, &out[..len.clamp(0, 64) as usize])
                    }
                    _ => Err(fail(cx)),
                }
            }),
        )
        .ok()
        .map(Value::object)
}

/// Runs the scripts of the page until the app wants no more of it. 0 then, 1 when they had to be
/// stopped (`web_js_poll` knows why) or the engine did not start.
#[unsafe(no_mangle)]
unsafe extern "C" fn oxide_page() -> i32 {
    let top = 0u8;
    frontend::set_floor(core::ptr::from_ref(&top).addr().saturating_sub(512 * 1024));
    let mut config = RuntimeConfig::low_memory();
    config.options.native_stack_budget = 640 * 1024; // of the thread's 1 MB
    config.options.heap.max_bytes = unsafe { oxide_memory(2) };
    // Repeated animation allocations otherwise cause frequent full collections.
    // Allow one live set of headroom within the existing page budget.
    config.options.growth = 1.0;
    let _loaded = Loaded::new(); // goes after the runtime
    modules().top = core::ptr::from_ref(&top).addr();
    let Ok(mut rt) = timed(0, || Runtime::with_config(config)) else {
        return 1;
    };
    rt.set_host(Box::new(Page));
    rt.set_track_rejections(true);
    install_dynamic_compiler(&mut rt);
    let mut guarded = unsafe { web_js_no_eval() };
    if guarded {
        modules().no_eval = true;
        rt.set_compiler(guarded_compiler);
    }
    rt.set_module_host(ModuleHost { normalize, load: load_module });
    // The interpreter (feature "oracle"). Without the type hints of a TypeScript app the JIT mostly calls a helper for
    // each instruction: scripts took 1.1 to 2.1 times as long with it, and more memory (docs/modules/web.md, "No JIT").
    rt.backend_mode(2);
    let scripts = match timed(1, || crate::shell::page_scripts(&mut rt)) {
        Ok(all) => all,
        Err(text) => {
            log(&text);
            return 1;
        }
    };
    // web-url.js, then page.js, which answers the function that takes everything below
    let mut setup = None;
    for i in [1, 0] {
        match rt.call(rt.held(scripts[i]), Value::UNDEFINED, &[]) {
            Ok(v) => setup = Some(rt.hold(v)),
            Err(e) => {
                let text = rt.print_value(e.0);
                log(&text);
                return 1;
            }
        }
    }
    let Some(setup) = setup else {
        return 1;
    };
    let Some(bytes) = bytes_function(&mut rt) else {
        return 1;
    };
    let bytes = rt.hold(bytes);
    let Some(host) = host_function(&mut rt) else {
        return 1;
    };
    let host = rt.hold(host);
    // page.js runs the files that it shares with node itself, after it has given them what they look for.
    let mut args = Vec::from([host, bytes]);
    args.extend_from_slice(&scripts[2..]);
    let args: Vec<Value> = args.into_iter().map(|h| rt.held(h)).collect();
    let step = match timed(2, || rt.call(rt.held(setup), Value::UNDEFINED, &args)) {
        Ok(v) => rt.hold(v),
        Err(e) => {
            let text = rt.print_value(e.0);
            log(&text);
            return 1;
        }
    };
    let mut event = [0i32; 4];
    let mut errors: VecDeque<oxide_core::Handle> = VecDeque::new();
    loop {
        while rt.has_pending_jobs() {
            if unsafe { web_js_poll() } != 0 {
                return 1;
            }
            if let Err(e) = timed(7, || rt.run_pending_job()) {
                errors.push_back(rt.hold(e.0));
            }
        }
        rt.clear_kept_objects();
        let lost: Vec<Value> = rt.unhandled_rejections().iter().copied().take(20).collect();
        for promise in lost {
            // Slot 2 of a promise: a handler has it. The engine leaves the inner one of a module that threw in the list.
            let handled = promise.as_object().is_some_and(|p| rt.heap().internal_slot(p, 2) == Value::TRUE);
            if let Some((_, reason)) = rt.promise_state(promise).filter(|_| !handled) {
                errors.push_back(rt.hold(reason));
            }
        }
        rt.clear_unhandled_rejections();
        if unsafe { web_js_poll() } != 0 {
            return 1;
        }
        let args = match errors.front().copied() {
            Some(h) => [Value::int32(2), rt.held(h), Value::UNDEFINED, Value::UNDEFINED],
            None => event.map(Value::int32),
        };
        let answer = timed(8, || rt.call(rt.held(step), Value::UNDEFINED, &args));
        if modules().no_eval && !guarded {
            guarded = true; // page.js runs nothing between finding the policy and this
            modules().pass = false;
            rt.set_compiler(guarded_compiler);
        }
        if let Some(h) = errors.pop_front() {
            rt.release(h); // the event waits for the next round
        } else {
            event = [0; 4];
        }
        let v = match answer {
            Ok(v) => v,
            Err(e) => {
                if unsafe { web_js_poll() } != 0 {
                    return 1;
                }
                errors.push_back(rt.hold(e.0));
                continue;
            }
        };
        if v.as_string().is_some() {
            let source = rt.native_cx().string_lossy(v).unwrap_or_default();
            match eval_with(&mut rt, source.as_bytes(), &core::mem::take(&mut modules().name)) {
                Ok(_) => {}
                Err(Ok(thrown)) => errors.push_back(rt.hold(thrown)),
                Err(Err(text)) => match rt.native_cx().new_string(&text) {
                    Ok(v) => errors.push_back(rt.hold(v)),
                    Err(_) => return 1,
                },
            }
            continue;
        }
        if rt.has_pending_jobs() || !errors.is_empty() || event[0] != 0 {
            continue;
        }
        let ms = v.as_f64().unwrap_or(-1.0) as i32;
        if unsafe { web_js_idle(ms, event.as_mut_ptr()) } < 0 {
            return 0;
        }
    }
}

fn log(text: &str) {
    let mut r = Reply { text: core::ptr::null(), len: 0, number: 0.0, kind: 0 };
    unsafe { web_js_host(100, [0i32; 3].as_ptr(), text.as_ptr(), text.len(), text.as_ptr(), 0, &mut r) };
}
