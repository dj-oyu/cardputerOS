use super::{Rc, Runtime, Throw, Value, error};
use alloc::{ffi::CString, string::String};
use oxide_core::{ErrorKind, NativeCx};

#[repr(C)]
#[derive(Default)]
struct Completion {
    token: i32,
    op: i32,
    rc: i32,
    data: *const u8,
    size: usize,
    fields: [i64; 4],
}

include!("../node/http_lines.rs");
unsafe extern "C" {
    fn cz_vt_wcwidth(cp: u32) -> i32;
    fn node_ws_accept(key: *const u8, out: *mut u8);
    fn node_ws_header(header: *mut u8, opcode: u8, len: usize, key: u32) -> usize;
    fn node_ws_mask(data: *mut u8, n: usize, key: u32);
    fn node_ws_decode(header: *const u8, got: usize) -> i32;
    fn oxide_reading(state: bool);
    fn oxide_stdin(buf: *mut u8) -> i32;
    fn oxide_exit(code: i32);
    fn oxide_arg(index: i32) -> *const core::ffi::c_char;
    fn oxide_base64(src: *const u8, len: usize, dst: *mut u8) -> usize;
    fn oxide_codec_new(bits: i32, level: i32, encode: bool) -> *mut u8;
    fn oxide_codec_drop(c: *mut u8);
    fn oxide_codec_run(
        c: *mut u8,
        src: *const u8,
        n: u32,
        dst: *mut u8,
        m: u32,
        finish: bool,
    ) -> i32;
    fn oxide_hash_new(bits: i32, key: *const u8, n: usize) -> *mut u8;
    fn oxide_hash_run(d: *mut u8, p: *const u8, n: usize, out: *mut u8) -> i32;
    fn oxide_hash_drop(d: *mut u8);
    fn cz_ct_memeq(a: *const u8, b: *const u8, n: usize) -> i32;
    fn cz_random_bytes(dst: *mut u8, n: usize);
    fn cz_secure_zero(dst: *mut u8, n: usize);
    fn oxide_buffer_free(p: *const u8);
    fn oxide_socket(
        op: i32,
        id: i32,
        a: *const i8,
        b: *const i8,
        data: *const u8,
        n: usize,
        rx: *mut *const u8,
        addr: *mut i8,
        value: i32,
    ) -> i32;
    fn oxide_fs_submit(
        token: i32,
        op: i32,
        path: *const i8,
        dest: *const i8,
        slot: i32,
        offset: i64,
        data: *const u8,
        size: usize,
        sync: *mut Completion,
    ) -> i32;
    fn oxide_fs_peek(out: *mut Completion) -> bool;
    fn oxide_fs_release();
    pub(super) fn oxide_active() -> bool;
}

// NativeCx traces the host object's lifetime. This also covers abandoned
// hashes when the VM exits before digest() or a final GC.
struct Hash(*mut u8);
impl Drop for Hash {
    fn drop(&mut self) {
        unsafe {
            oxide_hash_drop(self.0);
        }
    }
}

struct Codec(core::cell::Cell<*mut u8>);
impl Codec {
    fn close(&self) {
        unsafe {
            oxide_codec_drop(self.0.replace(core::ptr::null_mut()));
        }
    }
}
impl Drop for Codec {
    fn drop(&mut self) {
        self.close();
    }
}

// Object brands come from the heap, never from JS properties. In particular
// no proxy trap, getter, or Symbol.toStringTag can influence the answer.
fn predicate(cx: &mut NativeCx, value: Value, name: Value) -> bool {
    use oxide_core::{ObjectKind as K, bytecode::flags, heap::object::InternalTag as T};
    let Some(id) = value.as_object() else {
        return false;
    };
    let Some(key) = cx.string_repr(name) else {
        return false;
    };
    let mut buf = [0u8; 32];
    let mut n = 0;
    for unit in key.units() {
        if n >= buf.len() || unit > 127 {
            return false;
        }
        buf[n] = unit as u8;
        n += 1;
    }
    let kind = cx.object_kind(id);
    let tag = cx.heap().internal_tag(id);
    match &buf[..n] {
        b"isArgumentsObject" => kind == K::Arguments,
        b"isArrayBuffer" => tag == T::ArrayBuffer,
        b"isAsyncFunction" => cx
            .function_kind_flags(id)
            .is_some_and(|f| f & flags::ASYNC != 0),
        b"isBigIntObject" => kind == K::BigIntWrapper,
        b"isBooleanObject" => kind == K::BooleanWrapper,
        b"isDate" => kind == K::Date,
        b"isGeneratorFunction" => cx
            .function_kind_flags(id)
            .is_some_and(|f| f & flags::GENERATOR != 0),
        b"isGeneratorObject" => matches!(tag, T::Generator | T::AsyncGenerator),
        b"isMap" => tag == T::Map,
        b"isMapIterator" => tag == T::MapIterator,
        b"isModuleNamespaceObject" => kind == K::ModuleNamespace,
        b"isNativeError" => cx.is_error(value),
        b"isNumberObject" => kind == K::NumberWrapper,
        b"isPromise" => tag == T::Promise,
        b"isProxy" => kind == K::Proxy,
        b"isRegExp" => kind == K::RegExp,
        b"isSet" => tag == T::Set,
        b"isSetIterator" => tag == T::SetIterator,
        b"isSharedArrayBuffer" => tag == T::SharedArrayBuffer,
        b"isStringObject" => kind == K::StringWrapper,
        b"isSymbolObject" => kind == K::SymbolWrapper,
        b"isWeakMap" => tag == T::WeakMap,
        b"isWeakSet" => tag == T::WeakSet,
        b"isAnyArrayBuffer" => matches!(tag, T::ArrayBuffer | T::SharedArrayBuffer),
        b"isBoxedPrimitive" => matches!(
            kind,
            K::StringWrapper
                | K::NumberWrapper
                | K::BigIntWrapper
                | K::BooleanWrapper
                | K::SymbolWrapper
        ),
        b"isArrayBufferView" => matches!(tag, T::DataView | T::TypedArray),
        b"isDataView" => tag == T::DataView,
        b"isTypedArray" => tag == T::TypedArray,
        other => cx
            .typed_array_view(id)
            .is_some_and(|(k, _, _, _)| other.strip_prefix(b"is") == Some(k.name().as_bytes())),
    }
}

fn invalid(cx: &mut NativeCx) -> Throw {
    Throw(
        cx.new_error(ErrorKind::Type, "Invalid I/O argument")
            .unwrap_or(Value::UNDEFINED),
    )
}

fn buffer(cx: &mut NativeCx, data: &[u8]) -> Result<Value, Throw> {
    let id = cx.new_array_buffer(data.len())?;
    if !data.is_empty() {
        cx.array_buffer_write(id, 0, data)?;
    }
    Ok(Value::object(id))
}

fn view<'a>(cx: &'a NativeCx, value: Value) -> Option<&'a [u8]> {
    let (_, id, offset, len) = cx.typed_array_view(value.as_object()?)?;
    let n = len?;
    if n == 0 {
        return Some(&[]);
    }
    cx.array_buffer_bytes(id)?
        .get(offset..offset.checked_add(n)?)
}

// The JS bridge normalizes arguments before crossing the VM boundary.
// Negative codes are codecs; nonnegative codes are the existing fs operations.
pub(super) fn binding(rt: &mut Runtime) -> Result<Value, i32> {
    let f = rt
        .native_cx()
        .new_host_function(
            "io",
            7,
            false,
            &[],
            Rc::new(|cx, call| {
                let Some(op) = call.arg(cx, 0).as_int32() else {
                    return Err(invalid(cx));
                };
                let arg = call.arg(cx, 1);
                if op == -1 {
                    let Some(s) = cx.string_lossy(arg) else {
                        return Err(invalid(cx));
                    };
                    return if call.arg(cx, 2).as_bool() == Some(true) {
                        Ok(Value::number(s.len() as f64))
                    } else {
                        buffer(cx, s.as_bytes())
                    };
                }
                if op == -16 {
                    let Some(s) = cx.string_lossy(arg) else {
                        return Err(invalid(cx));
                    };
                    // Every four ASCII symbols produce three bytes. Non-ASCII
                    // UTF-8 bytes are ignored, so this is also an upper bound.
                    let mut dst = alloc::vec::Vec::<u8>::with_capacity(s.len() * 3 / 4);
                    unsafe {
                        let n = oxide_base64(s.as_ptr(), s.len(), dst.as_mut_ptr());
                        dst.set_len(n);
                    }
                    return buffer(cx, &dst);
                }
                if op == -13 {
                    return cx
                        .new_string(include_str!("../node/sd/buffer-numbers.js"))
                        .map_err(|_| Throw(Value::UNDEFINED));
                }
                if op == -12 {
                    let Some(repr) = cx.string_repr(arg) else {
                        return Err(invalid(cx));
                    };
                    let limit = call.arg(cx, 2).as_f64().unwrap_or(0.) as usize;
                    let mode = call.arg(cx, 3).as_int32().unwrap_or(0);
                    let bytes: alloc::vec::Vec<u8> = match mode {
                        0 => char::decode_utf16(repr.units().take(limit.saturating_add(1)))
                            .flat_map(|ch| {
                                let mut buf = [0u8; 4];
                                let n = ch
                                    .unwrap_or(char::REPLACEMENT_CHARACTER)
                                    .encode_utf8(&mut buf)
                                    .len();
                                buf.into_iter().take(n)
                            })
                            .take(limit.saturating_add(1))
                            .collect(),
                        1 => repr.units().map(|u| u as u8).take(limit).collect(),
                        _ => repr
                            .units()
                            .flat_map(u16::to_le_bytes)
                            .take(limit)
                            .collect(),
                    };
                    return buffer(cx, &bytes);
                }
                if op == -15 {
                    let Some((_, id, offset, Some(len))) =
                        arg.as_object().and_then(|o| cx.typed_array_view(o))
                    else {
                        return Err(invalid(cx));
                    };
                    let width = call.arg(cx, 2).as_int32().unwrap_or(0) as usize;
                    if !matches!(width, 2 | 4 | 8) || len % width != 0 {
                        return Err(invalid(cx));
                    }
                    let mut block = [0u8; 4096];
                    for at in (0..len).step_by(block.len()) {
                        let n = (len - at).min(block.len());
                        cx.array_buffer_read(id, offset + at, &mut block[..n])?;
                        for word in block[..n].chunks_exact_mut(width) {
                            word.reverse();
                        }
                        cx.array_buffer_write(id, offset + at, &block[..n])?;
                        if at % 65536 == 0 && unsafe { super::native_poll() } != 0 {
                            return Err(invalid(cx));
                        }
                    }
                    return Ok(Value::UNDEFINED);
                }
                if op == -14 {
                    let key = call.arg(cx, 2);
                    let byte;
                    let needle = if let Some(n) = key.as_f64() {
                        byte = [n as u32 as u8];
                        &byte[..]
                    } else if let Some(data) = view(cx, key) {
                        data
                    } else {
                        return Err(invalid(cx));
                    };
                    let start = call.arg(cx, 3).as_f64().unwrap_or(0.) as usize;
                    let end = call.arg(cx, 4).as_f64().unwrap_or(0.) as usize;
                    let forward = call.arg(cx, 5).as_bool() == Some(true);
                    let wide = call.arg(cx, 6).as_bool() == Some(true);
                    let n = needle.len() - if wide { needle.len() % 2 } else { 0 };
                    let Some(bytes) = view(cx, arg)
                        .and_then(|s| s.get(start..end))
                        .filter(|s| n > 0 && n <= s.len())
                    else {
                        return Ok(Value::int32(-1));
                    };
                    let pos = unsafe {
                        super::search::cz_node_search(
                            bytes.as_ptr(),
                            bytes.len(),
                            needle.as_ptr(),
                            n,
                            forward,
                            wide,
                        )
                    };
                    return Ok(if pos == usize::MAX {
                        Value::int32(-1)
                    } else {
                        Value::number((start + pos) as f64)
                    });
                }
                if op == -26 {
                    let next = (arg.as_bool() == Some(true)).then(|| call.arg(cx, 2));
                    return Ok(cx.async_context(next));
                }
                if op == -25 {
                    let field = arg.as_int32().ok_or_else(|| invalid(cx))?;
                    let bytes = match field {
                        0..=3 => unsafe { super::oxide_memory(field) },
                        4 => cx.heap().buffer_bytes(),
                        5 => cx.heap().used_bytes(),
                        6 => cx.heap().bytes(),
                        _ => return Err(invalid(cx)),
                    };
                    return Ok(Value::number(bytes as f64));
                }
                if op == -22 {
                    use oxide_core::{PropertyFlags, heap::atom::KeyKind};
                    let Some(id) = arg.as_object() else {
                        return Err(invalid(cx));
                    };
                    if cx.object_kind(id) == oxide_core::ObjectKind::Proxy {
                        return Ok(Value::UNDEFINED);
                    }
                    let symbols = call.arg(cx, 2).as_bool() == Some(true);
                    let heap = cx.heap();
                    // Only the shape can contribute non-index properties. Dense
                    // Array and TypedArray elements never enter the key list.
                    let mut keys = alloc::vec::Vec::new();
                    for (key, flags, _) in heap.shape_entries(heap.header(id).shape) {
                        if !flags.has(PropertyFlags::ENUMERABLE) {
                            continue;
                        }
                        match key.kind() {
                            KeyKind::String(k) if heap.string(k).array_index == u32::MAX => {
                                keys.push(Value::string(k))
                            }
                            KeyKind::Symbol(k) if symbols && !heap.symbol(k).private => {
                                keys.push(Value::symbol(k))
                            }
                            _ => {}
                        }
                    }
                    return cx.new_array_from(&keys).map(Value::object);
                }
                if op == -23 {
                    let Some(s) = cx.string_repr(arg) else {
                        return Err(invalid(cx));
                    };
                    let width = char::decode_utf16(s.units())
                        .map(|c| c.unwrap_or(char::REPLACEMENT_CHARACTER) as u32)
                        .filter(|&c| c >= 32 && c != 127)
                        .map(|c| unsafe { cz_vt_wcwidth(c) })
                        .sum();
                    return Ok(Value::int32(width));
                }
                if op == -24 {
                    let code = call.arg(cx, 2).as_int32().ok_or_else(|| invalid(cx))?;
                    if code == 0 {
                        let Some(key) = cx.string_lossy(arg).filter(|s| s.len() == 24) else {
                            return Err(invalid(cx));
                        };
                        let mut out = [0u8; 29];
                        unsafe {
                            node_ws_accept(key.as_ptr(), out.as_mut_ptr());
                        }
                        let accept = core::str::from_utf8(&out[..28]).map_err(|_| invalid(cx))?;
                        return cx.new_string(accept).map_err(|_| Throw(Value::UNDEFINED));
                    }
                    let Some(data) = view(cx, arg) else {
                        return Err(invalid(cx));
                    };
                    if matches!(code, -2 | -4 | -10) && data.len() == 14 {
                        return Ok(Value::int32(unsafe {
                            node_ws_decode(data.as_ptr(), (-code) as usize)
                        }));
                    }
                    if !(1..=10).contains(&code) || data.len() > 16 * 1024 * 1024 {
                        return Err(invalid(cx));
                    }
                    let mut mask = [0u8; 4];
                    unsafe {
                        cz_random_bytes(mask.as_mut_ptr(), 4);
                    }
                    let key = u32::from_ne_bytes(mask);
                    let mut header = [0u8; 14];
                    let n =
                        unsafe { node_ws_header(header.as_mut_ptr(), code as u8, data.len(), key) };
                    let mut frame = alloc::vec::Vec::with_capacity(n + data.len());
                    frame.extend_from_slice(&header[..n]);
                    frame.extend_from_slice(data);
                    unsafe {
                        node_ws_mask(frame[n..].as_mut_ptr(), data.len(), key);
                    }
                    return buffer(cx, &frame);
                }
                if op == -19 {
                    if let Some(state) = arg.as_bool() {
                        unsafe {
                            oxide_reading(state);
                        }
                    } else if arg.is_undefined() {
                        let mut buf = [0u8; 256];
                        let n = unsafe { oxide_stdin(buf.as_mut_ptr()) };
                        if n > 0 {
                            return buffer(cx, &buf[..n as usize]);
                        }
                    } else if let Some(bytes) = view(cx, arg) {
                        unsafe {
                            super::oxide_write(bytes.as_ptr(), bytes.len());
                        }
                    } else {
                        return Err(invalid(cx));
                    }
                    return Ok(Value::UNDEFINED);
                }
                if op == -20 {
                    let i = arg.as_int32().ok_or_else(|| invalid(cx))?;
                    let p = unsafe { oxide_arg(i) };
                    if p.is_null() {
                        return Ok(Value::UNDEFINED);
                    }
                    let s = unsafe { core::ffi::CStr::from_ptr(p) }.to_string_lossy();
                    return cx.new_string(&s).map_err(|_| Throw(Value::UNDEFINED));
                }
                if op == -21 {
                    unsafe {
                        oxide_exit(arg.as_int32().unwrap_or(1));
                    }
                    return Err(Throw(Value::UNDEFINED));
                }
                if op == -18 {
                    let key = call.arg(cx, 2);
                    return Ok(Value::bool(predicate(cx, arg, key)));
                }
                if op == -17 {
                    let x = call.arg(cx, 2);
                    let y = call.arg(cx, 3);
                    if let Some(bits) = arg.as_int32() {
                        let level = x.as_int32().ok_or_else(|| invalid(cx))?;
                        let encode = y.as_bool().ok_or_else(|| invalid(cx))?;
                        let c = unsafe { oxide_codec_new(bits, level, encode) };
                        if c.is_null() {
                            return Err(invalid(cx));
                        }
                        return cx
                            .new_host_object(None, Rc::new(Codec(core::cell::Cell::new(c))))
                            .map(Value::object)
                            .map_err(|_| invalid(cx));
                    }
                    let Some(c) = arg
                        .as_object()
                        .and_then(|id| cx.host_data(id))
                        .and_then(|h| h.downcast::<Codec>().ok())
                    else {
                        return Err(invalid(cx));
                    };
                    if x.is_undefined() {
                        c.close();
                        return Ok(Value::UNDEFINED);
                    }
                    let Some((_, id, offset, Some(m @ 1..=16384))) =
                        y.as_object().and_then(|o| cx.typed_array_view(o))
                    else {
                        return Err(invalid(cx));
                    };
                    let finish = call.arg(cx, 4).as_bool() == Some(true);
                    let Some(src) = view(cx, x).filter(|v| v.len() <= 16384) else {
                        return Err(invalid(cx));
                    };
                    // Never alias the VM's read-only ArrayBuffer loan with a mutable view.
                    let mut out = alloc::vec![0u8;m];
                    let rc = unsafe {
                        oxide_codec_run(
                            c.0.get(),
                            src.as_ptr(),
                            src.len() as u32,
                            out.as_mut_ptr(),
                            m as u32,
                            finish,
                        )
                    };
                    if rc < 0 {
                        return Err(Throw(
                            cx.new_error(ErrorKind::Type, "Invalid compressed data")
                                .unwrap_or(Value::UNDEFINED),
                        ));
                    }
                    cx.array_buffer_write(id, offset, &out[..((rc >> 15) & 32767) as usize])?;
                    return Ok(Value::int32(rc));
                }
                if op == -11 {
                    let x = call.arg(cx, 2);
                    let y = call.arg(cx, 3);
                    match arg.as_int32() {
                        Some(0) => {
                            let bits = x.as_int32().ok_or_else(|| invalid(cx))?;
                            let (p, n) = if y.is_undefined() {
                                (core::ptr::null(), 0)
                            } else if let Some(key) = view(cx, y) {
                                (key.as_ptr(), key.len())
                            } else {
                                return Err(invalid(cx));
                            };
                            let d = unsafe { oxide_hash_new(bits, p, n) };
                            if d.is_null() {
                                return Err(invalid(cx));
                            }
                            return cx
                                .new_host_object(None, Rc::new(Hash(d)))
                                .map(Value::object)
                                .map_err(|_| invalid(cx));
                        }
                        Some(code @ (1 | 2)) => {
                            let Some(d) = x
                                .as_object()
                                .and_then(|id| cx.host_data(id))
                                .and_then(|h| h.downcast::<Hash>().ok())
                            else {
                                return Err(invalid(cx));
                            };
                            if code == 1 {
                                let Some(bytes) = view(cx, y) else {
                                    return Err(invalid(cx));
                                };
                                if unsafe {
                                    oxide_hash_run(
                                        d.0,
                                        bytes.as_ptr(),
                                        bytes.len(),
                                        core::ptr::null_mut(),
                                    )
                                } != 0
                                {
                                    return Err(invalid(cx));
                                }
                                return Ok(Value::UNDEFINED);
                            }
                            let mut out = [0u8; 64];
                            let n = unsafe {
                                oxide_hash_run(d.0, core::ptr::null(), 0, out.as_mut_ptr())
                            };
                            let value = if n > 0 {
                                buffer(cx, &out[..n as usize])
                            } else {
                                Err(invalid(cx))
                            };
                            unsafe {
                                cz_secure_zero(out.as_mut_ptr(), out.len());
                            }
                            return value;
                        }
                        Some(3) => {
                            let Some((_, id, off, Some(n))) =
                                x.as_object().and_then(|id| cx.typed_array_view(id))
                            else {
                                return Err(invalid(cx));
                            };
                            if n > 65536 {
                                return Err(invalid(cx));
                            }
                            let mut chunk = [0u8; 1024];
                            for at in (0..n).step_by(chunk.len()) {
                                let len = chunk.len().min(n - at);
                                unsafe {
                                    cz_random_bytes(chunk.as_mut_ptr(), len);
                                }
                                let rc = cx.array_buffer_write(id, off + at, &chunk[..len]);
                                unsafe {
                                    cz_secure_zero(chunk.as_mut_ptr(), len);
                                }
                                rc?;
                            }
                            return Ok(Value::UNDEFINED);
                        }
                        Some(4) => {
                            let (Some(a), Some(b)) = (view(cx, x), view(cx, y)) else {
                                return Err(invalid(cx));
                            };
                            if a.len() != b.len() {
                                return Err(Throw(
                                    cx.new_error(ErrorKind::Range, "Different lengths")
                                        .unwrap_or(Value::UNDEFINED),
                                ));
                            }
                            return Ok(Value::bool(
                                unsafe { cz_ct_memeq(a.as_ptr(), b.as_ptr(), a.len()) } != 0,
                            ));
                        }
                        _ => return Err(invalid(cx)),
                    }
                }
                if op == -10 {
                    let Some(bytes) = view(cx, arg) else {
                        return Err(invalid(cx));
                    };
                    let Some(at) = call.arg(cx, 2).as_int32() else {
                        return Err(invalid(cx));
                    };
                    let Some(bytes) = bytes.get(at as usize..).filter(|s| !s.is_empty()) else {
                        return Err(invalid(cx));
                    };
                    let bytes = &bytes[..bytes.len().min(16384)];
                    let line = &bytes[..peek_line_len(bytes).map_or(bytes.len(), |(_, n)| n)];
                    if line
                        .iter()
                        .any(|&b| !matches!(b, b' '..=b'~' | b'\n' | b'\r' | b'\t'))
                    {
                        return Err(invalid(cx));
                    }
                    let line = String::from(core::str::from_utf8(line).unwrap());
                    return cx.new_string(&line).map_err(|_| Throw(Value::UNDEFINED));
                }
                if op == -9 {
                    let code = arg.as_int32().ok_or_else(|| invalid(cx))?;
                    let id = call.arg(cx, 2).as_int32().ok_or_else(|| invalid(cx))?;
                    let text = |i| {
                        cx.string_lossy(call.arg(cx, i))
                            .and_then(|s| CString::new(s).ok())
                    };
                    let a = text(3);
                    let b = text(4);
                    if !call.arg(cx, 4).is_undefined() && b.is_none() {
                        return Err(invalid(cx));
                    }
                    let bytes = if code == 6 || code == 27 {
                        let Some(data) = view(cx, call.arg(cx, if code == 6 { 3 } else { 5 }))
                        else {
                            return Err(invalid(cx));
                        };
                        data
                    } else {
                        &[]
                    };
                    let ptr = |s: &Option<CString>| {
                        s.as_ref().map_or(core::ptr::null(), |s| s.as_ptr().cast())
                    };
                    let mut rx = core::ptr::null();
                    let mut addr = [0u8; 16];
                    let rc = unsafe {
                        oxide_socket(
                            code,
                            id,
                            ptr(&a),
                            ptr(&b),
                            bytes.as_ptr(),
                            bytes.len(),
                            &mut rx,
                            addr.as_mut_ptr().cast(),
                            call.arg(cx, 6).as_int32().unwrap_or(0),
                        )
                    };
                    if code == 25 && rc > 0 {
                        let bytes = if rc == 1 {
                            &[][..]
                        } else {
                            unsafe { core::slice::from_raw_parts(rx, (rc - 1) as usize) }
                        };
                        let packet = buffer(cx, bytes);
                        if !rx.is_null() {
                            unsafe {
                                oxide_buffer_free(rx);
                            }
                        }
                        let Some(meta) = call.arg(cx, 5).as_object() else {
                            return Err(invalid(cx));
                        };
                        cx.array_buffer_write(meta, 0, &addr[..6])?;
                        return packet;
                    }
                    if (20..=22).contains(&code) && addr[0] != 0 {
                        let ip = core::ffi::CStr::from_bytes_until_nul(&addr)
                            .unwrap()
                            .to_str()
                            .unwrap();
                        return cx.new_string(ip).map_err(|_| Throw(Value::UNDEFINED));
                    }
                    if code == 5 && (1..=4096).contains(&rc) {
                        // The next read reuses rx. Copy before returning to JS.
                        return buffer(cx, unsafe { core::slice::from_raw_parts(rx, rc as usize) });
                    }
                    if (code == 12 || code == 13) && rc > 0 {
                        let ip = core::ffi::CStr::from_bytes_until_nul(&addr)
                            .unwrap()
                            .to_str()
                            .unwrap();
                        return cx
                            .new_string(&alloc::format!("{ip}:{rc}"))
                            .map_err(|_| Throw(Value::UNDEFINED));
                    }
                    return Ok(Value::int32(rc));
                }
                if op < 0 {
                    let Some(bytes) = view(cx, arg) else {
                        return Err(invalid(cx));
                    };
                    let s = match op {
                        -2 => String::from_utf8_lossy(bytes).into_owned(),
                        -3 => return Ok(Value::bool(bytes.is_ascii())),
                        -4 => return Ok(Value::bool(core::str::from_utf8(bytes).is_ok())),
                        -5 => bytes.iter().map(|b| char::from(b & 127)).collect(),
                        -6 => {
                            let units = bytes
                                .chunks_exact(2)
                                .map(|b| u16::from_le_bytes([b[0], b[1]]))
                                .collect::<alloc::vec::Vec<_>>();
                            return cx
                                .new_string_units(&units)
                                .map_err(|_| Throw(Value::UNDEFINED));
                        }
                        -7 => bytes.iter().copied().map(char::from).collect(),
                        -8 => {
                            let Some(other) = view(cx, call.arg(cx, 2)) else {
                                return Err(invalid(cx));
                            };
                            return Ok(Value::int32(bytes.cmp(other) as i32));
                        }
                        _ => return Err(invalid(cx)),
                    };
                    return cx.new_string(&s).map_err(|_| Throw(Value::UNDEFINED));
                }
                let path = |i| {
                    cx.string_lossy(call.arg(cx, i))
                        .and_then(|s| CString::new(s).ok())
                };
                let src = path(2);
                let dst = path(3);
                let token = arg.as_int32().unwrap_or(0);
                let slot = call.arg(cx, 4).as_int32().unwrap_or(-1);
                let Some(off) = call.arg(cx, 5).as_f64() else {
                    return Err(invalid(cx));
                };
                if !off.is_finite() || off.abs() > 9007199254740991.0 {
                    return Err(invalid(cx));
                }
                let payload = call.arg(cx, 6);
                let string = cx.string_lossy(payload);
                let (data, n) = if let Some(ref s) = string {
                    (s.as_ptr(), s.len())
                } else if let Some(bytes) = view(cx, payload) {
                    (bytes.as_ptr(), bytes.len())
                } else if let Some(len) = payload
                    .as_f64()
                    .filter(|v| *v >= 0.0 && *v <= 65536.0 && *v == (*v as usize) as f64)
                {
                    (core::ptr::null(), len as usize)
                } else if payload.is_undefined() {
                    (core::ptr::null(), 0)
                } else {
                    return Err(invalid(cx));
                };
                let mut result = Completion::default();
                let rc = unsafe {
                    oxide_fs_submit(
                        token,
                        op,
                        src.as_ref()
                            .map_or(core::ptr::null(), |s| s.as_ptr().cast()),
                        dst.as_ref()
                            .map_or(core::ptr::null(), |s| s.as_ptr().cast()),
                        slot,
                        off as i64,
                        data,
                        n,
                        if token == -1 {
                            &mut result
                        } else {
                            core::ptr::null_mut()
                        },
                    )
                };
                if token != -1 || rc != 0 {
                    return Ok(Value::int32(rc));
                }
                if !result.data.is_null() {
                    let bytes = unsafe { core::slice::from_raw_parts(result.data, result.size) };
                    let value = buffer(cx, bytes);
                    unsafe {
                        oxide_buffer_free(result.data);
                    }
                    return value;
                }
                if matches!(op, 7 | 29 | 30 | 31) {
                    let mut raw = [0u8; 32];
                    for (dst, x) in raw.chunks_exact_mut(8).zip(result.fields) {
                        dst.copy_from_slice(&(x as f64).to_le_bytes());
                    }
                    return buffer(cx, &raw);
                }
                Ok(Value::UNDEFINED)
            }),
        )
        .map_err(|_| error("Cannot install I/O"))?;
    Ok(Value::object(f))
}

pub(super) fn complete(rt: &mut Runtime, dispatch: Value) -> Result<bool, i32> {
    let mut c = Completion::default();
    if !unsafe { oxide_fs_peek(&mut c) } {
        return Ok(false);
    }
    let value = if c.rc == 0 && !c.data.is_null() {
        let bytes = unsafe { core::slice::from_raw_parts(c.data, c.size) };
        buffer(&mut rt.native_cx(), bytes)
    } else {
        Ok(Value::UNDEFINED)
    };
    unsafe { oxide_fs_release() };
    let value = value.map_err(|_| error("Cannot allocate I/O result"))?;
    let [a, b, d, e] = c.fields.map(|n| Value::number(n as f64));
    rt.call(
        dispatch,
        Value::UNDEFINED,
        &[
            Value::int32(c.token),
            Value::int32(c.op),
            Value::int32(c.rc),
            value,
            a,
            b,
            d,
            e,
        ],
    )
    .map_err(|e| error(&rt.print_value(e.0)))?;
    Ok(true)
}
