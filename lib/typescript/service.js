// Persistent Language Service. The editor serializes queries with previews.
// The host provides source data only. No project code is executed.
// The freestanding engine has no ICU. TypeScript uses a bound Collator
// comparator to order its completion entries. Use stable code-unit order.
if (!globalThis.Intl?.Collator) {
    globalThis.Intl ??= {};
    Intl.Collator = class {
        constructor() { this.compare = (a, b) => a < b ? -1 : a > b ? 1 : 0; }
        static supportedLocalesOf() { return []; }
    };
}

globalThis.zcodeQuery = (() => {
    let root;
    const lib = "lib.es5.d.ts";
    const library = ts.ScriptSnapshot.fromString(standardLib);
    const ui = ts.ScriptSnapshot.fromString(globalThis.uiDeclarations || "");
    const isView = name => /\.[jt]sx$/i.test(name);
    const normalize = name => name.replace(/\.(ts|tsx|jsx)$/i, ext => ext.toLowerCase());
    let version = 0, source, snapshot;
    const files = new Map();
    const leaf = name => name.replace(/^\//, "");
    const options = {
        target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext,
        strict: true, skipLibCheck: true, types: [], moduleResolution: ts.ModuleResolutionKind.Bundler,
        allowJs: true, checkJs: true, jsx: ts.JsxEmit.React,
        jsxFactory: "UI.createElement", jsxFragmentFactory: "UI.Fragment",
    };
    const service = ts.createLanguageService({
        getCompilationSettings: () => options,
        getCurrentDirectory: () => "",
        getDefaultLibFileName: () => lib,
        getScriptFileNames: () => {
            const names = [root, ...files.keys()];
            if (names.some(isView)) names.push("/__cardputer_ui.d.ts");
            return names;
        },
        getScriptKind: name => ts.getScriptKindFromFileName(name.toLowerCase()),
        getScriptVersion: name => leaf(name) === root ? String(version) : files.get(leaf(name))?.version || "0",
        getScriptSnapshot: name => name === "/__cardputer_ui.d.ts" ? ui :
            leaf(name) === root ? snapshot : leaf(name) === lib ? library : files.get(leaf(name))?.snapshot,
        fileExists: name => leaf(name) === root || leaf(name) === lib || files.has(leaf(name)),
        readFile: name => leaf(name) === root ? source : leaf(name) === lib ? standardLib : files.get(leaf(name))?.text,
        useCaseSensitiveFileNames: () => true,
        getNewLine: () => "\n",
    });
    return (kind, pos, text, query, name = "main.ts", siblings = {}) => {
        if (kind === "ui") return JSON.stringify(zcodeUI(JSON.parse(query)));
        name = normalize(name);
        if (siblings) siblings = Object.fromEntries(Object.entries(siblings).map(([file, body]) => [normalize(file), body]));
        if (isView(name) && !globalThis.uiDeclarations) throw Error("Missing ui.d.ts");
        if (siblings) {
            for (const file of files.keys()) if (!(file in siblings)) files.delete(file);
            for (const [file, raw] of Object.entries(siblings)) {
                const body = raw.replace(/^\uFEFF/, "").replace(/\r\n/g, "\n");
                if (files.get(file)?.text !== body)
                    files.set(file, { text: body, snapshot: ts.ScriptSnapshot.fromString(body), version: String(++version) });
            }
        }
        if (root !== name || source !== text) {
            root = name;
            source = text;
            snapshot = ts.ScriptSnapshot.fromString(source);
            version++;
        }
        const rows = [];
        // One complete row per result. Offsets and lengths count UTF-16 units.
        function add(span, label, file = root) {
            if (rows.length >= 64 || !span || !label) return;
            rows.push(span.start + "\t" + span.length + "\t" +
                label.replace(/[\x00-\x20]+/g, " ").trim().slice(0, 240) + (file === root ? "" : "\t" + file) + "\n");
        }
        if (kind === "check") {
            const errors = service.getSyntacticDiagnostics(root)
                .concat(service.getSemanticDiagnostics(root));
            errors.sort((a, b) => a.start - b.start);
            for (const e of errors.slice(0, 64)) {
                const p = e.file.getLineAndCharacterOfPosition(e.start);
                add(e, "TS" + e.code + " " + (p.line + 1) + ":" + (p.character + 1) +
                    " " + ts.flattenDiagnosticMessageText(e.messageText, " "));
            }
        } else if (kind === "hover") {
            const info = service.getQuickInfoAtPosition(root, pos);
            if (info) add(info.textSpan, ts.displayPartsToString(info.displayParts) +
                "  " + ts.displayPartsToString(info.documentation));
        } else if (kind === "complete") {
            const list = service.getCompletionsAtPosition(root, pos, {
                includeCompletionsForModuleExports: false, includeCompletionsWithInsertText: false,
            });
            const token = ts.getTokenAtPosition(service.getProgram().getSourceFile(root), Math.max(0, pos - 1));
            const start = token && ts.isIdentifier(token) && token.end >= pos ? token.getStart() : pos;
            const prefix = source.slice(start, pos).toLowerCase();
            for (const item of list?.entries || []) {
                if (item.hasAction || item.isSnippet || !item.name.toLowerCase().startsWith(prefix)) continue;
                if (item.name.length > 180 || /[\x00-\x1f]/.test(item.name)) continue;
                add(item.replacementSpan || list.optionalReplacementSpan ||
                    { start, length: start === pos ? 0 : token.end - start }, item.name);
                if (rows.length === 64) break;
            }
        } else {
            const entries = kind === "definition" ? service.getDefinitionAtPosition(root, pos)
                : kind === "references" ? service.getReferencesAtPosition(root, pos)
                : service.getNavigateToItems(query, 64, undefined, false, true);
            for (const item of entries || []) {
                const fileName = leaf(item.fileName);
                if (fileName !== root && !files.has(fileName)) continue;
                const file = service.getProgram().getSourceFile(item.fileName);
                if (!file) continue;
                const p = file.getLineAndCharacterOfPosition(item.textSpan.start);
                const at = file.getPositionOfLineAndCharacter(p.line, 0);
                const line = file.text.slice(at, at + 120).split("\n")[0].trim();
                add(item.textSpan, (fileName === root ? "" : fileName + " ") + (p.line + 1) + ":" + (p.character + 1) + "  " +
                    (kind === "symbols" ? item.name + "  " + item.kind : line), fileName);
                if (rows.length === 64) break;
            }
        }
        return rows.join("");
    };
})();

// Expose SDK declarations even before a component appears in the user's source.
globalThis.zcodeUI = function(symbols) {
    const file=ts.createSourceFile("ui.d.ts",uiDeclarations,ts.ScriptTarget.Latest);
    const types=new Map();
    function collect(statements,scope) {
        for (const item of statements) {
            if (!item.name) continue;
            const name=scope+item.name.text;
            if (ts.isModuleDeclaration(item) && ts.isModuleBlock(item.body))
                collect(item.body.statements,name+".");
            else types.set(name,item.getText(file));
        }
    }
    collect(file.statements,"");
    return Object.fromEntries(symbols.map(s=>[s,types.get(s) ?? "未定義"]));
};
