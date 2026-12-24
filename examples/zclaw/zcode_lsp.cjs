// LSP over stdio for ZCode's virtual workspace. Never load project modules.
const fs = require("node:fs");
const path = require("node:path");
const dir = path.resolve(process.argv[2]);
global.ts = require(path.join(dir, "typescript.js"));
global.standardLib = fs.readFileSync(path.join(dir, "lib.es5.d.ts"), "utf8");
global.uiDeclarations = fs.readFileSync(path.join(dir, "ui.d.ts"), "utf8");
require(path.join(dir, "service.js"));

const docs = new Map();
const methods = {
    hover:"hover", definition:"definition", references:"references",
    completion:"complete", diagnostic:"check"
};
const prefix = "file:///wt/"+(process.argv[3] || "radio")+"/";
function offset(text, {line, character}) {
    const lines = text.split("\n");
    if (!Number.isInteger(line) || !Number.isInteger(character) || line < 0 ||
        line >= lines.length || character < 0 || character > lines[line].length)
        throw Error("Invalid UTF-16 position");
    return lines.slice(0,line).reduce((n,s)=>n+s.length+1,0)+character;
}
function position(text, index) {
    const lines = text.slice(0,index).split("\n");
    return {line:lines.length-1,character:lines.at(-1).length};
}
function dispatch(method, params) {
    if (method==="initialize") return {capabilities:{
        positionEncoding:"utf-16", textDocumentSync:1, hoverProvider:true,
        definitionProvider:true, referencesProvider:true, completionProvider:{triggerCharacters:["."]},
        diagnosticProvider:{interFileDependencies:true,workspaceDiagnostics:false}
    }};
    if (method==="initialized" || method==="shutdown") return null;
    if (method==="exit") return null;
    if (method==="zcode/uiTypes") return zcodeUI(params.symbols);
    if (method==="zcode/projectDiagnostics") {
        const errors=[];
        for (const file of docs.keys()) {
            const report=dispatch("textDocument/diagnostic",{textDocument:{uri:prefix+file}});
            for (const item of report.items) errors.push(file+": "+item.message);
        }
        return errors;
    }
    const uri=params?.textDocument?.uri;
    if (!uri?.startsWith(prefix)) throw Error("Expected "+prefix+"NAME.ts");
    const file=uri.slice(prefix.length);
    if (!/^[A-Za-z][A-Za-z0-9_-]{0,31}\.tsx?$/.test(file)) throw Error("Invalid document");
    if (method==="textDocument/didClose") return docs.delete(file);
    if (method==="textDocument/didOpen" || method==="textDocument/didChange") {
        const text=method.endsWith("Open")?params.textDocument.text:params.contentChanges.at(-1).text;
        docs.set(file,text.replace(/\r\n/g,"\n"));
        return null;
    }
    const kind=methods[method.replace(/^textDocument\//,"")];
    if (!kind || !docs.has(file)) throw Error("Unknown request or unopened document");
    const text=docs.get(file);
    const siblings=Object.fromEntries([...docs].filter(([name])=>name!==file));
    const pos=kind==="check"?0:offset(text,params.position);
    const rows=zcodeQuery(kind,pos,text,"",file,siblings).split("\n").filter(Boolean).map(row=>{
        const [start,len,label,target=file]=row.split("\t");
        const body=docs.get(target);
        const range={start:position(body,+start),end:position(body,+start + +len)};
        return {label,range,uri:prefix+target};
    });
    if (kind==="hover") return rows.length?
        {contents:{kind:"plaintext",value:rows[0].label},range:rows[0].range}:null;
    if (kind==="check") return {kind:"full",items:rows.map(({label,range})=>({
        range,severity:1,source:"ts",code:label.split(" ")[0],message:label
    }))};
    if (kind==="complete") return rows.map(({label,range})=>({label,textEdit:{range,newText:label}}));
    return rows.map(({range,uri})=>({range,uri}));
}
let buffer=Buffer.alloc(0);
process.stdin.on("data",chunk=>{
    buffer=Buffer.concat([buffer,chunk]);
    for (;;) {
        const end=buffer.indexOf("\r\n\r\n");
        if (end<0) return;
        const length=Number(/Content-Length: *(\d+)/i.exec(buffer.toString("ascii",0,end))?.[1]);
        if (!Number.isSafeInteger(length) || length>2**21) throw Error("Invalid LSP length");
        if (buffer.length<end+4+length) return;
        const request=JSON.parse(buffer.toString("utf8",end+4,end+4+length));
        buffer=buffer.subarray(end+4+length);
        const {method,params,id}=request;
        if (method==="exit") { process.stdin.pause(); return; }
        const response={jsonrpc:"2.0",id};
        try { response.result=dispatch(method,params); }
        catch (e) { response.error={code:-32602,message:e.message}; }
        if (id===undefined) continue;
        const json=JSON.stringify(response);
        process.stdout.write("Content-Length: "+Buffer.byteLength(json)+"\r\n\r\n"+json);
    }
});
