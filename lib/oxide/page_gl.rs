//! The WebGL calls that a page makes thousands of times a frame, written to the command list of lib/web/webgl.js without
//! running a script. Each function does the usual case only and leaves everything else (errors, a full or empty list,
//! values of another type) to the function of webgl.js it was made from, which stays the definition of the call.
use alloc::{rc::Rc, string::String};
use oxide_core::heap::buffer::ElementKind;
use oxide_core::value::ObjectId;
use oxide_core::vm::native::{HostFn, NativeCall};
use oxide_core::{ErrorKind, KeyKind, NativeCx, PropertyFlags, PropertyKey, Throw, Value};

/// Room that a list always keeps, as FULL in webgl.js.
const SPARE: usize = 24;
const LAST: usize = 16;

/// The names of what a context and a location keep under the symbol `core` of webgl.js.
#[derive(Clone, Copy)]
struct Names {
    core: PropertyKey,
    c: PropertyKey,
    at: PropertyKey,
    n: PropertyKey,
    i: PropertyKey,
}

/// An own property that is plain data, with its slot.
fn own(cx: &NativeCx<'_>, object: ObjectId, key: PropertyKey) -> Option<(u32, Value)> {
    let (slot, flags) = cx.heap().lookup_own(object, key)?;
    (flags.bits() & (PropertyFlags::ACCESSOR | PropertyFlags::AUTOINIT) == 0).then(|| (slot, cx.heap().get_slot(object, slot)))
}
fn object(cx: &NativeCx<'_>, from: Value, key: PropertyKey) -> Option<ObjectId> {
    own(cx, from.as_object()?, key)?.1.as_object()
}

/// Adds a command, unless the list is empty or nearly full: then webgl.js has something to do first.
fn put(cx: &mut NativeCx<'_>, c: ObjectId, names: &Names, bytes: &[u8]) -> Option<()> {
    let (slot, n) = own(cx, c, names.n)?;
    let n = usize::try_from(n.as_int32()?).ok().filter(|&n| n > 0)?;
    let list = object(cx, Value::object(c), names.i)?;
    let (kind, buffer, at, len) = cx.typed_array_view(list)?;
    let count = bytes.len() / 4;
    if kind != ElementKind::Int32 || n + count + SPARE > len? {
        return None;
    }
    cx.array_buffer_write(buffer, at + n * 4, bytes).ok()?;
    cx.heap_mut().set_slot(c, slot, Value::int32((n + count) as i32));
    Some(())
}

/// What a function writes: the command, and the kind of the value as in gl.c with how many numbers it has.
#[derive(Clone, Copy)]
struct Uniform {
    op: u32,
    kind: u32,
    each: usize,
    form: i32,
}

/// form 0: (location, values), 1: (location, transpose, values), 2: (location, floats...), 3: (location, integers...)
fn uniform(cx: &mut NativeCx<'_>, call: &NativeCall, names: &Names, u: Uniform) -> Option<()> {
    let c = object(cx, call.this(cx), names.core)?;
    let place = object(cx, call.arg(cx, 0), names.core)?;
    if own(cx, place, names.c)?.1.as_object()? != c {
        return None;
    }
    let at = own(cx, place, names.at)?.1.as_int32().filter(|&at| at >= 0)?;
    let mut bytes = [0u8; (LAST + 4) * 4];
    for (dst, value) in bytes[..16].chunks_exact_mut(4).zip([u.op, at as u32, u.kind, 1]) {
        dst.copy_from_slice(&value.to_le_bytes());
    }
    let end = 16 + u.each * 4;
    let to = &mut bytes[16..end];
    match u.form {
        0 | 1 => {
            if u.form == 1 && call.arg(cx, 1).as_bool() != Some(false) {
                return None;
            }
            let (kind, buffer, from, len) = cx.typed_array_view(call.arg(cx, 1 + u.form as usize).as_object()?)?;
            if kind != ElementKind::Float32 || len? != u.each {
                return None;
            }
            to.copy_from_slice(cx.array_buffer_bytes(buffer)?.get(from..from + u.each * 4)?);
        }
        2 => {
            for (i, word) in to.chunks_exact_mut(4).enumerate() {
                word.copy_from_slice(&(call.arg(cx, i + 1).as_f64()? as f32).to_le_bytes());
            }
        }
        _ => {
            for (i, word) in to.chunks_exact_mut(4).enumerate() {
                word.copy_from_slice(&call.arg(cx, i + 1).as_int32()?.to_le_bytes());
            }
        }
    }
    put(cx, c, names, &bytes[..end])
}

fn integer(arg: Value) -> Option<i32> {
    arg.as_int32().or_else(|| {
        let f = arg.as_f64()?;
        let n = f as i32;
        (f == n as f64).then_some(n)
    })
}

/// Form 4: drawArrays (three integers) or drawElements (four). Keep validation
/// in gl.c. Negative byte offsets are rejected on the JS side before enqueue.
fn draw(cx: &mut NativeCx<'_>, call: &NativeCall, names: &Names, op: u32, count: usize) -> Option<()> {
    let c = object(cx, call.this(cx), names.core)?;
    let mut bytes = [0u8; 20];
    bytes[..4].copy_from_slice(&op.to_le_bytes());
    let end = 4 + count * 4;
    for (i, word) in bytes[4..end].chunks_exact_mut(4).enumerate() {
        let v = integer(call.arg(cx, i))?;
        if i == 3 && v < 0 {
            return None;
        }
        word.copy_from_slice(&v.to_le_bytes());
    }
    put(cx, c, names, &bytes[..end])
}

/// (slow, core, name, length, form, op, kind, each): `slow` with a short way for the usual call.
pub(crate) fn quick(cx: &mut NativeCx<'_>, call: &NativeCall, first: usize) -> Result<Value, Throw> {
    let slow = call.arg(cx, first);
    let core = call.arg(cx, first + 1);
    let name: String = cx.string_lossy(call.arg(cx, first + 2)).unwrap_or_default();
    let mut n = [0i32; 5];
    for (i, slot) in n.iter_mut().enumerate() {
        *slot = call.arg(cx, first + 3 + i).as_int32().unwrap_or(-1);
    }
    let [length, form, op, kind, each] = n;
    let key = cx.key_from_symbol(core);
    let valid = match form {
        0..=3 => (1..=LAST as i32).contains(&each),
        4 => matches!(each, 3 | 4),
        _ => false,
    };
    let (Some(core_key), true) = (key, cx.is_callable(slow) && valid) else {
        return Err(Throw(cx.new_error(ErrorKind::Type, "Expected a function and a symbol").unwrap_or(Value::UNDEFINED)));
    };
    let none = || Throw(Value::UNDEFINED); // no memory
    // The function keeps what the keys name.
    let mut kept = [slow, core, Value::UNDEFINED, Value::UNDEFINED, Value::UNDEFINED, Value::UNDEFINED];
    let mut keys = [core_key; 4];
    for (i, text) in ["c", "at", "n", "i"].iter().enumerate() {
        let key = cx.key_from_units(&text.encode_utf16().collect::<alloc::vec::Vec<_>>()).map_err(|_| none())?;
        if let KeyKind::String(id) = key.kind() {
            kept[i + 2] = Value::string(id);
        }
        keys[i] = key;
    }
    let names = Names { core: core_key, c: keys[0], at: keys[1], n: keys[2], i: keys[3] };
    let u = Uniform { op: op as u32, kind: kind as u32, each: each as usize, form };
    let body: Rc<HostFn> = Rc::new(move |cx, call| {
        let written = if form == 4 {
            draw(cx, &call, &names, u.op, u.each)
        } else {
            uniform(cx, &call, &names, u)
        };
        if written.is_some() {
            return Ok(Value::UNDEFINED);
        }
        let (slow, this) = (call.data(cx, 0), call.this(cx));
        let args = call.args(cx).to_vec();
        cx.call(slow, this, &args)
    });
    cx.new_host_function(&name, length.max(0) as u32, false, &kept, body).map(Value::object).map_err(|_| none())
}
