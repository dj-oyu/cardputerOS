// node tests/host/zcode/service.cjs build/ts/tools/typescript
const assert = require("node:assert/strict");
const path = require("node:path");
const fs = require("node:fs");
const dir = path.resolve(process.argv[2]);
global.Intl = undefined; // match the bare-metal QuickJS environment
global.ts = require(path.join(dir, "typescript.js"));
global.standardLib = fs.readFileSync(path.join(dir, "lib.es5.d.ts"), "utf8");
global.uiDeclarations = fs.readFileSync(path.join(dir, "ui.d.ts"), "utf8");
require(path.join(dir, "service.js"));
const text = '// 日本😀\nconst point = { left: 1, right: 2 };\nconst n = point.left;\npoint.le';
const pos = text.indexOf("point.left");
const ask = (kind, at = pos, src = text, q = "") => zcodeQuery(kind, at, src, q);
assert.match(ask("hover"), /const point:.*left: number/);
assert.equal(ask("definition").split("\t")[0], String(text.indexOf("point")));
assert.equal(ask("references").trim().split("\n").length, 3);
assert.match(ask("symbols", pos, text, "point"), /point/);
assert.equal(ask("complete", text.length), (text.length - 2) + "\t2\tleft\n");
assert.match(ask("complete", text.length - 2, text.slice(0, -2)), /\tright\n/);
assert.match(ask("hover", pos+2, text.replace("1,", "'x',")), /string/);
assert.equal(ask("check", 0, "const a: string = 1;\nconst b: number = 's';").match(/TS2322/g).length, 2);
assert.equal(ask("check", 0, "const a: number = 1;"), "");
const importer = 'import { add } from "./math";\nadd(1);';
const folder = { "math.ts": "// 😀\r\nexport function add(n: number) { return n + 1; }" };
const sibling = kind => zcodeQuery(kind, importer.indexOf("add(1)"), importer, "add", "app.ts", folder);
assert.equal(sibling("check"), "");
assert.match(sibling("definition"), /^22\t3\tmath\.ts 2:17.*\tmath\.ts\n$/);
assert.match(sibling("references"), /math\.ts/);
assert.match(sibling("symbols"), /math\.ts/);
folder["math.ts"] = "export function add(n: string) { return n; }";
assert.match(sibling("check"), /TS2345/);
delete folder["math.ts"];
assert.match(sibling("check"), /TS2307/);
const view = 'export default function App(){return <Column gap={4}><Text>Hi</Text><Button onPress={redraw}>Go</Button></Column>}';
const checkView = (src, name) => zcodeQuery("check", 0, src, "", name, {});
for (const name of ["view.tsx", "view.jsx", "App.TSX"]) {
    assert.equal(checkView(view, name), "");
    assert.match(checkView(view.replace("{4}", '{"bad"}'), name), /TS2322/);
    assert.match(checkView(view.replace("{redraw}", "{3}"), name), /TS2322/);
    global.sourceName = name;
    global.sourceText = view;
    const result = require("node:vm").runInThisContext(fs.readFileSync(path.join(dir, "driver.js"), "utf8"));
    assert.match(result.output, /UI\.createElement\(Column/);
    assert.doesNotMatch(result.output, /React|jsx-runtime/);
}
assert.match(checkView("const x = Column;", "normal.ts"), /TS2304/);
const driver = new (require("node:vm").Script)(fs.readFileSync(path.join(dir, "driver.js"), "utf8"));
function emit(name, text) {
    global.sourceName = name;
    global.sourceText = text;
    return driver.runInThisContext();
}
const first = emit("a.tsx", view);
assert.equal(emit("a.tsx", view).output, first.output);
assert.match(emit("a.tsx", view.replace("Hi", "Edited")).output, /Edited/);
assert.match(emit("a.tsx", view.replace("{redraw}", "{3}")).error, /TS2322/);
assert.match(emit("a.ts", view).error, /TS/);
assert.match(emit("a.ts", "const x = Column;").error, /TS2304/);
assert.equal(emit("a.tsx", view).output, first.output);
const app = 'import {Meter} from "./Meter.js"; export default function App(){return <Meter/>}';
global.projectFiles = {
    "Meter.tsx": 'import {value} from "./logic.js"; export function Meter(){return <Text>{value}</Text>}',
    "logic.ts": "export const value: number = 10;",
    "unrelated.ts": "export const unused = 1;",
};
const modules = JSON.parse(emit("/wt/radio/App.tsx", app).output);
assert.deepEqual(Object.keys(modules).sort(), ["App.js","Meter.js","logic.js"]);
assert.match(modules["App.js"], /UI\.createElement\(Meter/);
assert.match(modules["Meter.js"], /from "\.\/logic.js"/);
global.projectFiles["logic.ts"] = 'export const value: number = "bad";';
assert.match(emit("/wt/radio/App.tsx",app).error, /logic.ts: TS2322/);
delete global.projectFiles["Meter.tsx"];
assert.match(emit("/wt/radio/App.tsx",app).error, /App.tsx: TS2307/);
delete global.projectFiles;
assert.equal(emit("a.tsx", view).output, first.output);
console.log("TypeScript language service passed");
