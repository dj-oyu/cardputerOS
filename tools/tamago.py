"""Build a freestanding SD probe with an explicitly installed TamaGo toolchain."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

tsgo = "-DCZ_SELFTEST_TSGO" in sys.argv
check = "-DCZ_SELFTEST_TSGO_CHECK" in sys.argv
emit = "-DCZ_SELFTEST_TSGO_EMIT" in sys.argv
esbuild = "-DCZ_SELFTEST_ESBUILD" in sys.argv
oxide = "-DCZ_OXIDE_CZC" in sys.argv
if oxide and not (esbuild and tsgo and check and not emit):
    sys.exit("CZ_OXIDE_CZC requires esbuild and tsgo check without emit")
if esbuild and ((tsgo and not oxide) or not {"-DCZ_SELFTEST_TAMAGO", "-DCZ_POOL_RESIDENT"}.issubset(sys.argv)):
    sys.exit("Use a separate esbuild probe with CZ_POOL_RESIDENT and CZ_SELFTEST_TAMAGO")
if emit and not check:
    sys.exit("CZ_SELFTEST_TSGO_EMIT requires CZ_SELFTEST_TSGO_CHECK")
if check and not tsgo:
    sys.exit("CZ_SELFTEST_TSGO_CHECK requires CZ_SELFTEST_TSGO")
if tsgo and not {"-DCZ_SELFTEST_TAMAGO", "-DCZ_POOL_RESIDENT"}.issubset(sys.argv):
    sys.exit("CZ_SELFTEST_TSGO requires CZ_POOL_RESIDENT and CZ_SELFTEST_TAMAGO")
if "-DCZ_SELFTEST_TAMAGO" not in sys.argv:
    print("{}")
    sys.exit(0)

out = Path(sys.argv[sys.argv.index("--out") + 1])
go = os.environ["TAMAGO"]
env = dict(os.environ, GOOS="tamago", GOARCH="arm64", CGO_ENABLED="0",
           GOOSPKG="cardputer.local/probe", GOTOOLCHAIN="local", GOPROXY="off",
           GOWORK="off", GOFLAGS="")
elf = out / "probe.elf"
base = int(re.search(r"^\tRamStart +uint = (0x\w+)", Path("lib/tamago/goos/cz.go").read_text(), re.M)[1], 16)
arena_file = "arena_check.go" if check or esbuild else "arena_base.go"
if oxide:
    arena_file = "arena_oxide.go"
arena_source = (Path("lib/tamago/goos") / arena_file).read_text()
arena = int(re.search(r"^const arenaMiB = (\d+)$", arena_source, re.M)[1]) << 20
flags = []
sources = ["main.go"]
if esbuild:
    import zipfile
    name = "github.com/evanw/esbuild"
    version = "v0.25.12"
    archive = Path("build/esdeps/es.zip")
    if not archive.exists() or hashlib.sha256(archive.read_bytes()).hexdigest() != (
            "841de17476284796baae9949f058c9ac1bec8aeab745c099e7bc10135dc200b9"):
        sys.exit(f"Expected https://proxy.golang.org/{name}/@v/{version}.zip in {archive}")
    with zipfile.ZipFile(archive) as z:
        z.extractall(out / "deps")
    module = (out / "deps" / f"{name}@{version}").resolve()
    (out / "esbuild.LICENSE.md").write_bytes((module / "LICENSE.md").read_bytes())
    mod = (out / "probe.mod").resolve()
    mod.write_text(Path("lib/tamago/go.mod").read_text() +
                   f'\nrequire {name} {version}\nreplace {name} => {json.dumps(module.as_posix())}\n')
    flags = ["-mod=readonly", f"-modfile={mod}", "-tags=tscheck,czesbuild"]
    sources.append("oxide_bundle.go" if oxide else "bundle.go")
if tsgo:
    sources.append("diagnostics.go")
    import tsgo_deps
    tsgo_deps.check(out)
    env["GOMODCACHE"] = str(tsgo_deps.CACHE)
    env["GOOSPKG"] = "github.com/microsoft/typescript-go/cardputer"
    # Go disallows overlays inside GOMODCACHE. Adapt only the verified
    # archive in this build directory, never modify the shared module cache.
    import zipfile
    name = "github.com/microsoft/typescript-go"
    version, _ = tsgo_deps.modules()[name]
    with zipfile.ZipFile(tsgo_deps.CACHE / "cache/download" / name / "@v" / (version + ".zip")) as z:
        z.extractall(out / "deps")
    module = (out / "deps" / f"{name}@{version}").resolve()
    def add_checkpoints(package, struct, method, counter, filename=None):
        source = module / f"internal/{package}/{filename or package}.go"
        code = source.read_text()
        for anchor, addition in [
            ("import (\n", '\t"runtime/goos"\n'),
            (f"type {struct} struct {{\n", "\tczSteps uint8\n"),
            (method + " {\n", f"\t{counter}.czSteps++\n\tif {counter}.czSteps == 0 {{ goos.Yield() }}\n"),
        ]:
            if code.count(anchor) != 1:
                sys.exit(f"Review tsgo cancellation checkpoints in {source}")
            code = code.replace(anchor, anchor + addition)
        source.write_text(code)

    add_checkpoints("parser", "Parser", "func (p *Parser) nextToken() ast.Kind", "p")
    add_checkpoints("binder", "Binder", "func (b *Binder) bind(node *ast.Node) bool", "b")
    if check:
        add_checkpoints("checker", "Checker", "func (c *Checker) checkSourceElement(node *ast.Node) bool", "c")
        # The pinned checker passes a nil message for sync iterables in
        # for-await. Supply the normal await diagnostic for invalid thenables
        # instead of dereferencing nil in ast.NewDiagnostic on bare metal.
        checker = module / "internal/checker/checker.go"
        code = checker.read_text()
        for field in ("yieldType", "returnType"):
            call = f"c.getAwaitedTypeEx(iterationTypes.{field}, errorNode, nil)"
            if code.count(call) != 1:
                sys.exit("Review tsgo AsyncFromSync diagnostics")
            code = code.replace(call, call[:-4] +
                "diagnostics.Type_of_await_operand_must_either_be_a_valid_promise_or_must_not_contain_a_callable_then_member)")
        # Invalid async yields already have a diagnostic. Preserve the
        # checker's error type in the union instead of inserting a nil Type.
        yielded = "c.getYieldedTypeOfYieldExpression(yieldExpr, yieldExprType, c.anyType, isAsync)"
        if code.count(yielded) != 1:
            sys.exit("Review tsgo async yield aggregation")
        checker.write_text(code.replace(yielded, f"core.OrElse({yielded}, c.errorType)"))
        # Keep the declarations in the SD executable, identical for both runs.
        libs = module / "internal/bundled/libs"
        if "-DCZ_OXIDE_SHELL" in sys.argv:
            # The generated module is unpacked afresh above. Keep the original
            # declarations intact and include the shell globals in its ES5 root.
            root = libs / "shell.d.ts"
            declarations = Path("lib/node/runtime.d.ts").read_text()
            builtins = {"timers": "timers.js", "timers/promises": "promises.js",
                        "http": "http.js", "https": "https.js",
                        "./http-agent.js": "http-agent.js", "./http-headers.js": "http-headers.js",
                        "./http-server.js": "http-server.js", "./diagnostics-state.js": "diagnostics-state.js",
                        "./web-streams-polyfill.js": "web-streams-polyfill.js",
                        "./fetch.js": "fetch.js", "./form-parser.js": "form-parser.js",
                        "ws": "ws.js", "console": "console.js",
                        "./console-impl.js": "console-impl.js", "./console-table.js": "console-table.js",
                        "process": "process.js", "module": "module.js",
                        "./resolve.js": "resolve.js", "./package-map.js": "package-map.js",
                        "util": "util.js", "util/types": "util-types.js",
                        "test": "test.js", "assert": "assert.js", "assert/strict": "assert-strict.js",
                        "async_hooks": "async-hooks.js",
                        "diagnostics_channel": "diagnostics-channel.js",
                        "./parse-args.js": "parse-args.js", "./comparisons.js": "comparisons.js",
                        "querystring": "querystring.js", "perf_hooks": "perf-hooks.js",
                        "crypto": "crypto.js", "zlib": "zlib.js",
                        "stream/web": "stream-web.js", "./web-codecs.js": "web-codecs.js",
                        "stream/consumers": "stream-consumers.js",
                        "dns": "dns-callback.js", "dns/promises": "dns.js",
                        "dgram": "dgram.js", "./callbacks.js": "callbacks.js",
                        "net": "net.js", "tls": "tls.js", "./ip.js": "ip.js",
                        "events": "events.js", "path": "path.js", "os": "os.js",
                        "buffer": "buffer.js", "string_decoder": "string_decoder.js", "url": "url.js",
                        "fs": "fs.js", "./fs-sync.js": "fs-sync.js", "./file-blob.js": "file-blob.js",
                        "./read-stream.js": "read-stream.js", "./write-stream.js": "write-stream.js",
                        "stream": "stream.js", "stream/promises": "stream-promises.js",
                        "./readable-buffer.js": "readable-buffer.js", "./stream-adapters.js": "stream-adapters.js",
                        "./stream-operators.js": "stream-operators.js", "readline": "readline.js",
                        "readline/promises": "readline-promises.js",
                        "fs/promises": "fs-promises.js", "./validators.js": "validators.js",
                        "./file-handle.js": "file-handle.js", "./dir.js": "dir.js",
                        "./fs-paths.js": "fs-paths.js", "./fs-tree.js": "fs-tree.js"}
            if "-DCZ_OXIDE_WORKERS" in sys.argv:
                builtins["worker_threads"] = "worker_threads.js"
                declarations += "\n" + Path("lib/node/worker_threads.d.ts").read_text()
            # Use the complete Node SDK, including BuiltinModuleMap and bare aliases.
            std = ["es5", "es2015.core", "es2015.promise", "es2015.symbol",
                   "es2015.collection", "es2015.iterable", "es2016.array.include",
                   "es2018.asynciterable", "es2020.bigint", "esnext.disposable"]
            if "worker_threads" in builtins:
                std.append("es2017.sharedmemory")
            root.write_bytes(b"\n".join((libs / f"lib.{name}.d.ts").read_bytes() for name in std)
                             + b"\n" + declarations.encode())
            # Builtins are inputs to the bundle, just like the SD dependencies.
            fingerprint = hashlib.sha256(root.read_bytes())
            module_table = {}
            for spec, file in builtins.items():
                source = (Path("lib/node/sd") / file).read_text()
                # Replace the legacy loader callbacks with esbuild's cached
                # module initializers. Keep cycles lazy, especially FileHandle.
                hooks = {
                    "util": {"comparisons": "./comparisons.js", "parseArgs": "./parse-args.js"},
                    "fs": {"sync": "./fs-sync.js"},
                    "./file-handle.js": {"readStream": "./read-stream.js", "writeStream": "./write-stream.js",
                                         "readline": "node:readline"},
                    "stream": {"adapters": "./stream-adapters.js", "operators": "./stream-operators.js"},
                }
                for hook, target in hooks.get(spec, {}).items():
                    suffix = {"comparisons": ".default", "parseArgs": ".default", "sync": ".default", "operators": ".default", "adapters": ".default", "readStream": ".ReadStream", "writeStream": ".WriteStream"}.get(hook, "")
                    source = source.replace(f"import.meta.{hook}()", f'require("{target}"){suffix}')
                if spec == "async_hooks":
                    source = source.replace("import.meta.frame", "globalThis.__oxideFrame")
                if spec == "ws":
                    source = 'import {WebSocket} from "./fetch.js"; export {WebSocket}; export default WebSocket;'
                if spec in ("console", "./console-impl.js", "./console-table.js"):
                    source = source.replace("import.meta.print", "globalThis.__oxidePrint")
                    source = source.replace("import.meta.width", "globalThis.__oxideWidth")
                    source = source.replace("import.meta.util()", 'require("node:util").default')
                    source = source.replace("import.meta.table()", 'require("./console-table.js").default')
                    if spec == "console":
                        source = 'import "node:process";\n' + source.replace(
                            "import.meta.implementation()", 'require("./console-impl.js").default')
                        source += "\nglobalThis.console=instance;\n"
                if spec in ("process", "module"):
                    source = 'import {access as moduleAccess} from "./access.js";\n' + source.replace(
                        "import.meta.access", "moduleAccess")
                    source = source.replace("import.meta.ttyIO", "globalThis.__oxideTTY").replace(
                        "import.meta.exitVM", "globalThis.__oxideExit")
                if spec == "process":
                    # Keep the dynamic builtin registry out of plain tty users.
                    # Both entry points share exactly one set of streams.
                    a = source.index("let builtins;")
                    b = source.index("proc.getBuiltinModule=getBuiltinModule;")
                    core = source[source.index("import EventEmitter"):a] + source[b:].split("\n", 1)[1]
                    module_table["./process-core.js"] = core
                    fingerprint.update(core.encode())
                    source = (source[:source.index("import EventEmitter")] +
                              'import proc from "./process-core.js";\n'
                              'export * from "./process-core.js";\n'
                              'import {ERR_INVALID_ARG_TYPE} from "./validators.js";\n' +
                              source[a:b] +
                              'export default /* @__PURE__ */ Object.assign(proc,{getBuiltinModule});\n')
                if spec == "util/types":
                    predicates = re.findall(r"\bis[A-Z]\w+", source.split("} = types;")[0])
                    source = ("const test = globalThis.__oxideType; delete globalThis.__oxideType;\n" +
                              source.replace("import.meta.types", "{" + ",".join(
                                  f'{key}: value => test(value, "{key}")' for key in predicates) + "}"))
                    source = source.replace('test(value, "isModuleNamespaceObject")',
                        '(__czNamespaces?.has(value) || test(value, "isModuleNamespaceObject"))')
                if spec == "./parse-args.js":
                    source = source.replace("import.meta.argvStart", "globalThis.__oxideArgvStart")
                if spec == "buffer":
                    source = source.replace("Buffer,Blob,File,atob", "Buffer,atob", 1)
                    source = 'import {Blob,File} from "./fetch.js"; export {Blob,File};\n' + source
                if spec in ("fs", "stream/consumers"):
                    # These private helpers are installed by the fetch initializer.
                    # Resolve them only when the corresponding operation is used.
                    for helper in ("__czFileBlob", "__czCollectBytes"):
                        source = source.replace(f"globalThis.{helper};\ndelete globalThis.{helper};",
                                                f'{helper};')
                        if f"={helper};" in source or f"= {helper};" in source:
                            source = f'import {{{helper}}} from "./fetch.js";\n' + source

                if spec == "./web-codecs.js":
                    source = source.replace('import {createRequire} from "node:module";', "")
                    source = source.replace("let requireBuiltin;", "").replace(
                        "requireBuiltin ??= createRequire(import.meta.filename);", "").replace("requireBuiltin(", "require(")
                if spec == "./fetch.js":
                    # Injected files participate in every build. Keep the side effects
                    # of the shared installer inside a function so esbuild can drop
                    # it and its dynamic imports when no web binding is referenced.
                    names = ("fetch", "Headers", "Request", "Response", "Blob", "File", "FormData",
                             "__czCollectBytes", "__czFileBlob")
                    source = ("let web;\nfunction binding(name) {\nif (!web) {\n"
                              'const {ReadableStream, ReadableByteStreamController} = require("node:stream/web");\n' + source +
                              "\nweb = globalThis;\n}\nreturn web[name];\n}\n" +
                              "".join(f'export const {n} = /* @__PURE__ */ binding("{n}");\n'
                                      for n in names))
                    streams = ("ReadableStream", "ReadableByteStreamController", "WritableStream",
                               "TransformStream", "CompressionStream", "DecompressionStream",
                               "TextEncoderStream", "TextDecoderStream", "ByteLengthQueuingStrategy",
                               "CountQueuingStrategy", "ReadableStreamBYOBReader", "ReadableStreamBYOBRequest",
                               "ReadableStreamDefaultController", "ReadableStreamDefaultReader",
                               "WritableStreamDefaultController", "WritableStreamDefaultWriter",
                               "TransformStreamDefaultController")
                    source += 'function stream(name){ return require("node:stream/web")[name]; }\n'
                    source += "".join(f'export const {n} = /* @__PURE__ */ stream("{n}");\n' for n in streams)
                    websocket = Path("lib/node/sd/websocket.js").read_text().replace(
                        'import(secure ? "node:https" : "node:http")',
                        '(secure ? import("node:https") : import("node:http"))')
                    source += ("\nfunction socket(){\n" + websocket + "\nreturn globalThis.WebSocket;\n}\n"
                               "export const WebSocket=/* @__PURE__ */ socket();\n")
                    source += 'function proc(name){return require("./process-core.js")[name];}\n'
                    source += 'function builtin(){return require("node:process").getBuiltinModule;}\n'
                    for member in ("stdin", "stdout", "stderr", "getBuiltinModule", "exit", "on", "once", "off"):
                        get = ('builtin()' if member == "getBuiltinModule"
                               else f'proc("{member}")')
                        source += (f'const proc_{member} = /* @__PURE__ */ {get};\n'
                                   f'export {{ proc_{member} as "process.{member}" }};\n')
                    perf = ("performance", "Performance", "PerformanceEntry", "PerformanceMark",
                            "PerformanceMeasure", "PerformanceObserver", "PerformanceObserverEntryList")
                    source += 'function timing(name){return require("node:perf_hooks")[name];}\n'
                    source += "".join(f'export const {n} = /* @__PURE__ */ timing("{n}");\n' for n in perf)
                fingerprint.update(spec.encode() + b"\0" + source.encode() + b"\0")
                module_table[spec] = source
            public = [key for key in builtins if not key.startswith(".")] + ["path/posix"]
            loaders = "\n".join(f'loaders["{key}"] = () => require("node:{key}").default;' for key in public)
            access = Path("lib/oxide/access.js").read_text().replace("__OXIDE_BUILTINS__", loaders)
            module_table["./access.js"] = access
            fingerprint.update(access.encode())
            fingerprint.update(b"async-entry-v8")
            tag = fingerprint.hexdigest()
            (out / "oxide_policy.h").write_text(f'#define OXIDE_POLICY "{tag}"\n')
        names = ["shell.d.ts" if "-DCZ_OXIDE_SHELL" in sys.argv else "lib.es5.d.ts", "lib.decorators.d.ts", "lib.decorators.legacy.d.ts"]
        (libs / "czlib.go").write_text('package libs\nimport _ "embed"\n' + "".join(
            f'//go:embed {name}\nvar {ident} string\n'
            for name, ident in zip(names, ["ES5", "Decorators", "Legacy"])))
        if oxide:
            (libs / "cardputer.d.ts").write_bytes(Path("lib/typescript/ui.d.ts").read_bytes())
            with (libs / "czlib.go").open("a") as f:
                f.write('//go:embed lib.es2018.regexp.d.ts\nvar RegExp2018 string\n')
                f.write('//go:embed cardputer.d.ts\nvar CardputerUI string\n')
                shell = "-DCZ_OXIDE_SHELL" in sys.argv
                f.write("const ShellTag = " + json.dumps(tag if shell else "") + "\n")
                f.write("var Builtins = map[string]string" + json.dumps(module_table if shell else {}, ensure_ascii=False) + "\n")
        sources.append("oxide_check.go" if oxide else "check.go")
    if emit:
        add_checkpoints("transformers/tstransforms", "TypeEraserTransformer",
                        "func (tx *TypeEraserTransformer) visit(node *ast.Node) *ast.Node", "tx", "typeeraser")
        add_checkpoints("printer", "Printer", "func (p *Printer) emitStatement(node *ast.Statement)", "p")
        sources.append("emit.go")
    mod = (out / "probe.mod").resolve()
    def replacement(path):
        return json.dumps("./" + path.relative_to(out.resolve()).as_posix() if oxide else path.as_posix())

    mod.write_text((tsgo_deps.MOD / "tsgo.mod").read_text() +
                   f'\nreplace {name} => {replacement(module)}\n')
    mod.with_suffix(".sum").write_bytes((tsgo_deps.MOD / "tsgo.sum").read_bytes())
    flags = ["-mod=readonly", f"-modfile={mod}", "-tags=tsgo,tscheck" if check else "-tags=tsgo"]
    if oxide:
        # Enable lazy module loading for this private copy of esbuild.
        es = (out / "deps/github.com/evanw/esbuild@v0.25.12").resolve()
        if "-DCZ_OXIDE_SHELL" in sys.argv:
            # Back esbuild's package resolver with point lookups. Listing every
            # parent of node_modules would repeatedly scan the FAT root.
            for filename, hooks in {
                "fs_real.go": {
                    "func (fs *realFS) ReadDirectory(": """
    if goos.PackageStat != nil {
        if goos.PackageStat(dir) == 2 { return MakeEmptyDirEntries(dir), nil, nil }
        return DirEntries{}, syscall.ENOENT, syscall.ENOENT
    }""",
                    "func (fs *realFS) ReadFile(": """
    if goos.PackageRead != nil {
        if src, ok := goos.PackageRead(path); ok { return src, nil, nil }
        return "", syscall.ENOENT, syscall.ENOENT
    }""",
                },
                "fs.go": {"func (entries DirEntries) Get(": """
    if goos.PackageStat != nil && entries.dir != "" {
        switch goos.PackageStat(strings.TrimSuffix(entries.dir, "/") + "/" + query) {
        case 1: return &Entry{dir:entries.dir, base:query, kind:FileEntry}, nil
        case 2: return &Entry{dir:entries.dir, base:query, kind:DirEntry}, nil
        }
        return nil, nil
    }"""},
            }.items():
                fs_file = es / "internal/fs" / filename
                code = fs_file.read_text().replace("import (", 'import (\n "runtime/goos"', 1)
                for signature, hook in hooks.items():
                    pos = code.index("{", code.index(signature)) + 1
                    code = code[:pos] + hook + code[pos:]
                fs_file.write_text(code)
            # Script lowering normally creates an empty import.meta. Populate
            # the generated object per SD module, preserving TS byte offsets.
            # A bundled namespace is a plain object in esbuild's __export.
            # Track its identity privately, without consulting Symbol.toStringTag.
            runtime = es / "internal/runtime/runtime.go"
            runtime_code = runtime.read_text()
            marker = "export var __export = (target, all) => {"
            if runtime_code.count(marker) != 1:
                raise ValueError("unexpected esbuild namespace helper")
            runtime.write_text(runtime_code.replace(marker, marker +
                "\n\t\t\t;(__czNamespaces || (__czNamespaces = new WeakSet())).add(target)"))
            parser = es / "internal/js_parser/js_parser.go"
            code = parser.read_text()
            anchor = "importMetaStmt := js_ast.Stmt{Data: &js_ast.SLocal{"
            if code.count(anchor) != 1:
                raise ValueError("unexpected esbuild import.meta lowering")
            code = code.replace('import (', 'import (\n\t"net/url"\n\t"path"\n\t"runtime/goos"', 1)
            code = code.replace(anchor, """
        var meta js_ast.EObject
        if p.source.KeyPath.Namespace == "sd" {
            name := p.source.KeyPath.Text
            entry, _ := goos.Source()
            fileURL := url.URL{Scheme: "file", Path: name}
            text := func(value string) js_ast.Expr {
                return js_ast.Expr{Data: &js_ast.EString{Value: helpers.StringToUTF16(value)}}
            }
            meta.Properties = []js_ast.Property{
                {Key: text("main"), ValueOrNil: js_ast.Expr{Data:&js_ast.EBoolean{Value:entry==name}}},
                {Key: text("filename"), ValueOrNil: text(name)},
                {Key: text("dirname"), ValueOrNil: text(path.Dir(name))},
                {Key: text("url"), ValueOrNil: text(fileURL.String())},
            }
        }
        """ + anchor)
            before, after = code.split(anchor)
            parser.write_text(before + anchor + after.replace("&js_ast.EObject{}", "&meta", 1))
        em = es / "go.mod"
        em.write_text(em.read_text().replace("go 1.13", "go 1.27"))
        with mod.open("a") as f:
            print("require github.com/evanw/esbuild v0.25.12", file=f)
            print("replace github.com/evanw/esbuild => " + replacement(es), file=f)
        flags[-1] = "-tags=tsgo,tscheck,czesbuild,czoxide"
        sources.extend(["oxide_hints.go", "oxide_editor.go"])
    else:
        sources.append("tsgo.go")
# Finish every collection in one pause. With one P, no sysmon and a compiler
# that never blocks, a concurrent mark phase can stay open until the arena is
# full (lib/tamago/README.md, "Garbage collection").
godebug = "gcstoptheworld=1"
ldflags = f"-T {base+65536:#x} -R 0x1000 -X runtime.godebugDefault={godebug}"
if "-DCZ_OXIDE_SHELL" in sys.argv:
    ldflags += " -X main.shellBundle=1"
cwd = Path("lib/tamago")
if oxide:
    # Go records local replacements even with -trimpath. Keep both sides of
    # each replace inside the generated module, independent of checkout/-B.
    for src in sources:
        shutil.copyfile(cwd / src, out / src)
    shutil.copytree(cwd / "goos", out / "goos", dirs_exist_ok=True)
    shutil.copyfile(mod, out / "go.mod")
    (out / "go.sum").write_bytes(mod.with_suffix(".sum").read_bytes())
    flags = ["-trimpath", *(x for x in flags if not x.startswith("-modfile="))]
    cwd = out
subprocess.run([go, "build", "-p", "4", "-buildvcs=false", *flags, "-ldflags", ldflags,
                "-o", elf.resolve(), *sources], cwd=cwd, env=env, check=True)
cross = os.environ.get("CROSS", "aarch64-elf-")
def inspect(*cmd):
    return subprocess.check_output([cross + cmd[0], *cmd[1:], elf], text=True)

if inspect("nm", "-u").strip() or re.search(r"\bsvc\s+", inspect("objdump", "-d")):
    sys.exit("TamaGo probe contains unresolved symbols or system calls")

# Flatten PT_LOAD in the build, never interpret arbitrary ELF metadata in the OS.
raw = elf.read_bytes()
# The linker ignores -X for a variable that a newer runtime no longer has.
if godebug.encode() not in raw:
    sys.exit("The Go runtime did not take " + godebug)
entry, phoff = struct.unpack_from("<QQ", raw, 24)
stride, count = struct.unpack_from("<HH", raw, 54)
image = bytearray()
executable = False
writable = []
for i in range(count):
    kind, flags, offset, addr, _, size, mem, _ = struct.unpack_from("<II6Q", raw, phoff+i*stride)
    if kind in (2, 3):
        sys.exit("Unexpected dynamic linkage")
    if kind != 1:
        continue
    pos = addr - base
    if not (len(image) <= pos and pos >= 4096 and size <= mem and
            pos + mem <= arena-65536 and offset + size <= len(raw)):
        sys.exit("Unexpected PT_LOAD layout")
    if flags & 2:
        writable.append((addr, addr + mem))
    executable |= bool(flags & 1 and addr <= entry < addr + size)
    image.extend(bytes(pos - len(image)))
    image.extend(raw[offset:offset+size])
if not executable:
    sys.exit("Bad entry point")
(out / "probe.bin").write_bytes(image)
digest = hashlib.sha256(image).digest()
header = f"""#define PROBE_BASE 0x{base:x}ul
#define PROBE_ENTRY 0x{entry:x}ul
#define PROBE_SIZE {len(image)}u
#define ARENA_SIZE {arena}u
#ifdef CZ_OXIDE_SHELL
static const struct {{ char tag[8]; u8 hash[32]; }} compiler_id =
    {{"CZTOOL2", {{{','.join(map(str, digest))}}}}};
#define expected compiler_id.hash
#else
static const u8 expected[32] = {{{','.join(map(str, digest))}}};
#endif
"""
if check or esbuild:
    # TamaGo's sbrk keeps the high-water mark even when a GC frees pages.
    # Resolve its address from the exact image whose digest we just pinned.
    match = re.search(r"^([0-9a-fA-F]+) [Bb] runtime\.blocMax$", inspect("nm"), re.M)
    if not match or not any(lo <= int(match[1], 16) <= hi - 8 for lo, hi in writable):
        sys.exit("Cannot locate TamaGo runtime.blocMax inside a writable load segment")
    header += f"#define PROBE_BREAK_OFFSET {int(match[1], 16) - base}u\n"
(out / "probe.h").write_text(header)
print(f"TamaGo entry={entry:#x} size={len(image)} undefined=0 svc=0")
extra = ["lib/oxide/czc.c"] if oxide else []
if "-DCZ_OXIDE_SHELL" in sys.argv:
    extra.append("lib/oxide/shell.c")
print(json.dumps({"include": [str(out)], "sources": extra}))
