// The device frontend is no_std. Use its exact parser with std on the
// host, including the Linux stack guard's ::core::fs and thread_local!.
#![allow(dead_code, unused_imports, unexpected_cfgs)]
extern crate alloc;
extern crate std as core;
#[path = "../../third_party/quickjs-oxide/frontend/src/engine/mod.rs"]
mod engine;
#[path = "../../third_party/quickjs-oxide/frontend/src/source/mod.rs"]
mod source;
use std::{env, fs, path::PathBuf};
use engine::api::image::{compile_script_image_rust, DebugInfoMode};

fn floor() -> usize {
    usize::MAX // Ask the parser to discover the host thread's stack bounds.
}

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed=../../third_party/quickjs-oxide/frontend/src");
    if env::var_os("CARGO_FEATURE_SHELL").is_none() {
        return;
    }
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let precompile = env::var_os("CARGO_FEATURE_STATIC_BUILTINS").is_some();
    let mut module = String::new();
    let mut add = |id: &str, name: &str, js: &[u8]| {
        let expr = if precompile {
            compile_script_image_rust(js, name, DebugInfoMode::StripSource)
                .unwrap_or_else(|e| panic!("Oxide builtin {name}: {e}"))
        } else {
            fs::write(out.join(name), js).unwrap();
            format!("(include_bytes!({name:?}), {name:?})")
        };
        module.push_str(&format!("static {id}: Builtin = {expr};\n"));
    };
    for (id, path) in [
        ("EVENTS", "events.js"),
        ("RUNTIME", "../node/sd/runtime.js"),
        ("QUEUES", "../node/sd/task-queues.js"),
        ("WEB_CRYPTO", "../node/sd/web-crypto.js"),
        ("TEXT_CODECS", "../node/sd/text-codecs.js"),
        ("BYTES", "../node/sd/bytes.js"),
        ("URL", "../node/sd/web-url.js"),
        ("WEB_EVENTS", "../node/sd/web-events.js"),
        ("BINDINGS", "bindings.js"),
    ] {
        println!("cargo:rerun-if-changed={path}");
        let js = fs::read(path).unwrap_or_else(|e| panic!("{path}: {e}"));
        add(id, path.rsplit('/').next().unwrap(), &js);
    }
    println!("cargo:rerun-if-changed=../node/sd/ui.js");
    println!("cargo:rerun-if-changed=../node/sd/ui-elements.js");
    let ui = include_str!("../node/sd/ui.js");
    let elements = include_str!("../node/sd/ui-elements.js");
    let foreground = format!("((publish,surface)=>({ui})(publish,surface,({elements})()))");
    add("UI", "ui.js", foreground.as_bytes());
    if env::var_os("CARGO_FEATURE_WEB").is_some() {
        for (id, path) in [("WEB_FETCH", "../node/sd/fetch.js"), ("WEB_PAGE", "../web/page.js"), ("WEB_CANVAS", "../web/canvas.js"), ("WEB_GL", "../web/webgl.js"),
                           ("WEB_FORMS", "../web/forms.js"), ("WEB_STATE", "../web/state.js"), ("WEB_APIS", "../web/apis.js"), ("WEB_LOADS", "../web/loads.js")] {
            println!("cargo:rerun-if-changed={path}");
            add(id, path.rsplit('/').next().unwrap(), &fs::read(path).unwrap());
        }
        // What few pages use goes in as source: apis.js has it compiled at the first use, and no other page pays for it.
        // Node's streams are modules; here they are one function.
        let part = |path: &str, from: &str, to: &str| {
            println!("cargo:rerun-if-changed={path}");
            let js = fs::read_to_string(path).unwrap().replace('\r', "");
            let (_, rest) = js.split_once(from).unwrap_or_else(|| panic!("{path}: no {from:?}"));
            rest.split_once(to).unwrap_or_else(|| panic!("{path}: no {to:?}")).0.to_owned()
        };
        let streams = part("../node/sd/web-streams-polyfill.js", " */\n", "\nexport {");
        let names = part("../node/sd/web-streams-polyfill.js", "\nexport {", "}");
        let codecs = part("../node/sd/web-codecs.js", "const kDecodeStreamingOptions", "\nlet requireBuiltin;").replace("export class", "class");
        let all = format!("(() => {{\n\"use strict\";\n{streams}\nconst ERR_INVALID_ARG_TYPE = TypeError;\nconst kDecodeStreamingOptions{codecs}\n\
                           return {{{names}, TextEncoderStream, TextDecoderStream}};\n}})");
        fs::write(out.join("web-streams.js"), all).unwrap();
    }
    if env::var_os("CARGO_FEATURE_WORKERS").is_some() {
        println!("cargo:rerun-if-changed=workers.js");
        add("WORKERS", "workers.js", &fs::read("workers.js").unwrap());
    }
    add("ENTRY", "entry.js", b"globalThis.__czExports?.default");
    add("EXIT", "exit.js", b"process._emitExit?.() ?? process.exitCode");
    fs::write(out.join("builtins.rs"), module).unwrap();
}
