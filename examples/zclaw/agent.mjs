// CardputerOS owns the conversation, worktree, language service and test run.
import { readFileSync, writeFileSync, existsSync, mkdirSync, readdirSync } from "node:fs";
import {endpoint,infer} from "./inference.mjs";
import {progressGuard} from "./progress.mjs";
import {keys} from "./shared/expression.js";
const tree=process.argv[2], prompt=process.argv[3], root="/wt/"+tree+"/";
const mode=process.argv[4],readonly=mode!=="ask"&&mode!=="auto";
const readTools=["list_files","read_file","lsp_hover","lsp_definition","ui_types","lsp_diagnostics","show_diff","set_expression","git"];
const allowed=name=>tools.some(t=>t.function.name===name)&&
    (!readonly||readTools.includes(name));
const read=p=>readFileSync(p,"utf8"), json=p=>JSON.parse(read(p));
let model="",tokens=0,face="",tested=false,reviewed=false,changed=false;
const event=(kind,label,body,path="",patch="",end=false)=>soraLog(kind,label,body,path,patch,model,tokens,end);
const file=/^[A-Za-z][A-Za-z0-9_-]{0,31}\.tsx?$/;
const readable=/^[A-Za-z][A-Za-z0-9_-]{0,31}\.[jt]sx?$/;
const list=()=>readdirSync(root).filter(x=>file.test(x)).sort();
function requireThat(ok,msg){if(!ok)throw Error(msg)}
function source(name){
    requireThat(typeof name==="string" && readable.test(name),"Use a JS, JSX, TS or TSX file in this worktree");
    const s=read(root+name);
    requireThat(s.length<=16384 && !s.includes("\0"),"Invalid source or too large");
    return s;
}
function tool(name,description,...required){
    const properties={};
    for(const key of required) properties[key]=key==="symbols"?{type:"array",items:{type:"string"}}:{type:"string"};
    return {type:"function",function:{name,description,parameters:{type:"object",properties,required,additionalProperties:false}}};
}
const canBeckon=typeof soraSkin==="number"&&soraSkin===1;
let gesture="";
const expressionTool=tool("set_expression","Set Sora expression to one of "+keys.join(", "),"key");
if(canBeckon)expressionTool.function.parameters.properties.gesture={
    type:"string",enum:["beckon"],description:"任意。ユーザーを誘うときだけ、キツネが前足でおいでおいでをする。"
};
const tools=[
    tool("git","One local czgit command in "+tree+", no shell. status --short, diff [--cached], ls-files, log --oneline, rev-parse HEAD, rev-parse --abbrev-ref HEAD, branch, worktree list."+
        (readonly?" Read only.":" Only when requested: add FILE (one JS/TS source), restore --staged FILE, diff --cached before commit -m MESSAGE (whole index, no quotes), branch NAME [BASE], switch BRANCH, worktree add TREE BRANCH, merge --ff-only BRANCH. New worktrees do not change the active tree."),"command"),
    tool("list_files","List JS, JSX, TS and TSX files"),
    tool("read_file","Read source by filename","path"),
    tool("lsp_hover","Get TypeScript type at first occurrence of symbol","path","symbol"),
    tool("lsp_definition","Find symbol definition across files","path","symbol"),
    tool("ui_types","Get exact JSX SDK declarations in one batch","symbols"),
    tool("edit_file","Replace unique old_text with new_text. Empty old_text allowed only for new files.","path","old_text","new_text"),
    tool("lsp_diagnostics","Check all TypeScript and TSX files"),
    tool("run_tests","Compile App.tsx and execute GUI on CardputerOS, checking key interactions"),
    tool("show_diff","Review actual git status and git diff without staging"),
    expressionTool
];
function test(){
    tested=false;
    requireThat(!/\b(?:function|const|let|var)\s+redraw\b/.test(source("App.tsx")),
        "Remove the local redraw declaration. It hides the built-in global redraw(). Keep calls in button handlers.");
    const js=soraTool("build",root+"App.tsx","",0);
    const dir="/sd/zclaw/run"+Date.now();
    mkdirSync(dir);
    writeFileSync(dir+"/App.js",js);
    const has=existsSync(root+"check.json");
    const keys=has?json(root+"check.json"):[];
    requireThat(Array.isArray(keys)&&keys.length<=10&&keys.every(k=>["ENTER","LEFT","RIGHT","UP","DOWN"].includes(k)),"Invalid test keys");
    const path=dir+"/App.js";
    const states=JSON.parse(soraTool("probe",path,keys.map(k=>k[0]).join(""),0));
    if(has){
        const expected=json(root+"expected.json");
        requireThat(JSON.stringify(states)===JSON.stringify(expected),"First equivalent frame index including focus: "+JSON.stringify({keys,expected,states}));
    }
    tested=true;
    return "PASS "+path+" "+JSON.stringify({keys,states});
}
// Read the same declarations embedded in the SD tsgo compiler. Keep multiline
// signatures together. Only top-level and UI namespace declarations are public.
function uiTypes(names){
    const lines=read("/sd/zclaw/ui.d.ts").split("\n"),types=Object.create(null);
    let current="";
    for(const line of lines){
        const m=/^(    |)(?:declare )?(?:interface|type|function|class|const) (\w+)/.exec(line);
        if(m){
            current=(m[1]?"UI.":"")+m[2];
            types[current]=line.trim();
        }else if(line==="}")current="";
        else if(current && line.trim())types[current]+="\n"+line.trim();
    }
    return JSON.stringify(Object.fromEntries(names.map(name=>[name,types[name]||"未定義"])));
}
// Keep command arguments, patch bodies and absolute paths off the
// Home preview. Only announce tools which have passed the approval gate.
function preview(name,a){
    const p=typeof a?.path==="string"&&readable.test(a.path)?a.path:"";
    const verb={edit_file:"edit",read_file:"read",lsp_hover:"type",lsp_definition:"def"}[name];
    if(verb&&p)return verb+" "+p;
    if(name==="git"){
        const cmd=String(a?.command||"").trim().replace(/^(?:git|czgit) +/,"");
        return "git "+(/^[a-z-]{1,11}(?= |$)/.exec(cmd)?.[0]||"?");
    }
    return ({show_diff:"git diff",run_tests:"検証 App.tsx",list_files:"ls",
        ui_types:"UI 型情報",lsp_diagnostics:"TS 型検査"})[name];
}
function execute(name,a){
    requireThat(allowed(name),"Tool not available in this mode");
    const p=a.path;
    switch(name){
    case "git":{
        requireThat(typeof a.command==="string"&&!/[\0\r\n\t]/.test(a.command),"One git command required");
        const cmd=a.command.trim().replace(/^(?:git|czgit) +/,"");
        requireThat(cmd.length>0,"Use git status --short");
        const result=soraTool("git",tree,cmd,0);
        if(/^(switch |merge )/.test(cmd))tested=reviewed=false;
        return result||"(empty)";
    }
    case "list_files":return JSON.stringify(readdirSync(root).filter(x=>readable.test(x)).sort());
    case "read_file":return source(p);
    case "ui_types":
        requireThat(Array.isArray(a.symbols)&&a.symbols.length<=20,"symbols required");
        return uiTypes(a.symbols);
    case "lsp_hover": case "lsp_definition":{
        const pos=source(p).indexOf(a.symbol);
        requireThat(pos>=0,"Symbol not in file. Use ui_types for SDK declarations.");
        return soraTool(name.slice(4),root+p,"",pos)||"no match";
    }
    case "edit_file":{
        requireThat(typeof p==="string"&&file.test(p),"Invalid path");
        const path=root+p,exists=existsSync(path),before=exists?source(p):"";
        const {old_text:old,new_text:next}=a;
        requireThat(typeof old==="string"&&typeof next==="string"&&!next.includes("\0"),"Text required");
        const at=before.indexOf(old);
        requireThat(at>=0 && (old?before.lastIndexOf(old)===at:!before),"Read file again. Match must be unique.");
        const after=before.slice(0,at)+next+before.slice(at+old.length);
        requireThat(after.length<=16384 && after!==before,"Empty change or too large");
        if(exists)soraTool("replace",path,before+after,new TextEncoder().encode(before).length);
        else writeFileSync(path,after,{flag:"wx"});
        changed=true;tested=reviewed=false;
        const patch="--- "+p+"\n+++ "+p+"\n-"+old.replaceAll("\n","\n-")+"\n+"+next.replaceAll("\n","\n+");
        event(3,"edit_file",p+" 更新",path,patch);
        return "saved "+p;
    }
    case "lsp_diagnostics":return list().map(p=>{
        const d=soraTool("check",root+p,"",0);
        return d?p+"\n"+d:"";
    }).filter(Boolean).join("\n")||"OK";
    case "run_tests":return test();
    case "show_diff":{
        const diff=soraTool("git",tree,"status",0)+"\n"+soraTool("git",tree,"diff",0);
        reviewed=true;return diff;
    }
    case "set_expression":
        requireThat(keys.includes(a.key),"Invalid key");
        requireThat(a.gesture===undefined||(canBeckon&&a.gesture==="beckon"),"Invalid gesture");
        gesture=a.gesture||"";
        face=a.key;soraExchange("開発中","開発中","Sync Strata",model,face,4,gesture);return face;
    default:throw Error("Unknown tool");
    }
}
async function develop(){
    requireThat(/^[A-Za-z0-9_-]{1,16}$/.test(tree)&&prompt,"作業名と依頼を確認してね。");
    const cfg=json(endpoint);
    model=cfg.model;
    if(prompt==="@task"&&!soraGate(JSON.stringify({tree,name:"read_file",args:{path:"task.txt"}})))
        throw Error("task.txt の読み取りを中止しました。");
    const task=prompt==="@task"?read(root+"task.txt").trim():prompt;
    requireThat(task.length>0 && task.length<=4096,"依頼文は1〜4096文字です");
    event(0,readonly?"読取専用":mode==="ask"?"毎回承認":"すべて許可",task);
    const instructions=readonly?
        "読取専用。必要に応じてソース、型、差分を調べる。レビューはファイル名と根拠を示し、不明点や未検証の点を区別する。変更・実行はできない。":
        "変更依頼ではファイルを読み、型を確認してedit_fileで編集する。GUIは320x170、Column gap=6、Canvas幅296高さ106、下にRow。ui_typesでSDKを確認。redraw()はグローバル。TSX変更後はlsp_diagnostics、run_tests、show_diffで検証しエラーは修正。質問やレビューだけなら編集不要。";
    const messages=[{role:"system",content:"あなたはソラ。CardputerOSのQuickJS Oxideで作業する。日本語で簡潔に答える。必要なファイルはlist_filesで調べる。"+instructions},
        {role:"user",content:task}];
    const available=tools.filter(t=>allowed(t.function.name));
    const guard=progressGuard();
    for(;;){
        const result=await infer(cfg,messages,available),m=result.choices[0].message;
        tokens+=result.usage?.total_tokens||0;
        if(result.choices[0].finish_reason==="length"){
            guard.finish();
            event(4,"出力上限","応答を破棄。小さな変更に分けて再試行します。");
            messages.push({role:"user",content:"出力上限で変更は破棄されました。ファイル全体を再生成せず、必要な行だけをedit_fileで置換してください。"});
            continue;
        }
        const calls=m.tool_calls||[],content=m.content||"";
        if(!calls.length){
            if(content&&(!changed||tested&&reviewed))return content;
            guard.finish();
            messages.push({role:"assistant",content},{role:"user",content:changed?"run_tests成功、show_diff、最終報告まで続けて。":"調査結果を簡潔に報告して。"});
            if(content)event(1,"ソラ",content);
            continue;
        }
        messages.push({role:"assistant",content,tool_calls:calls});
        if(content)event(1,"ソラ",content);
        for(const call of calls){
            const {name,arguments:raw}=call.function;
            let answer,kind=name==="run_tests"||name==="lsp_diagnostics"?5:2;
            const args=typeof raw==="string"?JSON.parse(raw):raw;
            if(allowed(name)&&!soraGate(JSON.stringify({tree,name,args})))
                throw Error(name+" を許可しなかったため中止しました。");
            try{
                const label=allowed(name)&&preview(name,args);
                if(label)soraLog(label,name==="edit_file");
                answer=execute(name,args);
                if(name==="lsp_diagnostics"&&answer!=="OK")kind=4;
            }catch(e){answer=String(e);kind=4}
            guard.tool(name,args,answer);
            event(kind,name==="run_tests"?"GUI 実行テスト":name,String(typeof raw==="string"?raw:JSON.stringify(raw))+"\n"+answer);
            messages.push({role:"tool",tool_call_id:call.id,content:answer});
        }
        const warning=guard.finish();
        if(warning){
            event(4,"反復検出",warning);
            messages.push({role:"user",content:warning});
        }
    }
}
try{
    const reply=await develop();
    event(1,"ソラ",reply,"","",true);
    soraExchange(reply.slice(0,290),"完了","Sync Strata",model,face||"happy",4,gesture);
}catch(e){
    soraExchange(String(e).slice(0,290),"失敗","Sync Strata",model,"worry",4);
    event(4,"開発中断",String(e),"","",true);
}
