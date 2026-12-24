// Pure in-memory host. Never evaluate the user's code.
(() => {
    const ext = /\.(tsx|jsx)$/i.exec(globalThis.sourceName || "")?.[1].toLowerCase();
    const files = globalThis.projectFiles;
    const root = files ? sourceName.split("/").pop() : "main." + (ext || "ts"), lib = "lib.es5.d.ts";
    if (ext && !globalThis.uiDeclarations) throw Error("Missing ui.d.ts");
    // One entry per compiler session. The tool files are immutable for its
    // lifetime. Compare the actual text, including unsaved edits.
    const cache = globalThis.zcodeEmitCache ??= { declarations: new Map() };
    if (!files && cache.root === root && cache.source === sourceText) return cache.result;
    const options = {
        strict: true, target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext,
        skipLibCheck: true, types: [], moduleResolution: ts.ModuleResolutionKind.Bundler,
        allowJs: true, checkJs: true, jsx: ts.JsxEmit.React,
        jsxFactory: "UI.createElement", jsxFragmentFactory: "UI.Fragment",
    };
    const readFile = name => name === root ? sourceText : name === lib ? standardLib
        : name === "ui.d.ts" ? globalThis.uiDeclarations
        : files && Object.hasOwn(files, name) ? files[name] : undefined;
    const modules = Object.create(null);
    let output;
    const host = {
        getSourceFile(name, target) {
            const text = readFile(name);
            if (text === undefined) return undefined;
            if (name === root || (files && !name.endsWith(".d.ts"))) return ts.createSourceFile(name, text, target);
            if (!cache.declarations.has(name)) {
                // Keep parsing documentation for hover in the language service.
                // This single-file emitter only needs declaration types.
                const opts = typeof target === "number" ? { languageVersion: target } : target;
                cache.declarations.set(name, ts.createSourceFile(name, text,
                    { ...opts, jsDocParsingMode: ts.JSDocParsingMode.ParseForTypeInfo }));
            }
            return cache.declarations.get(name);
        },
        getDefaultLibFileName: () => lib,
        writeFile: (name, text) => {
            if (files) modules[name] = text;
            else if (name === "main.js") output = text;
        },
        getCurrentDirectory: () => "",
        getDirectories: () => [],
        fileExists: name => readFile(name) !== undefined,
        readFile, getCanonicalFileName: name => name,
        useCaseSensitiveFileNames: () => true, getNewLine: () => "\n",
    };
    const program = ts.createProgram(ext || files ? [root, "ui.d.ts"] : [root], options, host);
    const diagnostics = ts.getPreEmitDiagnostics(program);
    if (!diagnostics.length) diagnostics.push(...program.emit().diagnostics);
    const first = diagnostics[0];
    if (first) {
        const pos = first.file && first.start !== undefined
            ? first.file.getLineAndCharacterOfPosition(first.start) : { line: 0, character: 0 };
        return { start: first.file?.fileName === root ? first.start : undefined,
            length: first.length ?? 0,
            error: (files && first.file ? first.file.fileName + ": " : "") +
                "TS" + first.code + " " + (pos.line + 1) + ":" + (pos.character + 1)
            + " " + ts.flattenDiagnosticMessageText(first.messageText, " ") };
    }
    if (files) return { output: JSON.stringify(modules) };
    if (output === undefined) throw Error("No JavaScript emitted");
    cache.root = root;
    cache.source = sourceText;
    return cache.result = { output };
})();
