// CardputerOS owns the conversation, worktree, language service and test run.
import { readFileSync, writeFileSync, existsSync, mkdirSync, readdirSync } from "node:fs";
import {endpoint,infer,persona} from "./inference.mjs";
import {progressGuard} from "./progress.mjs";
import {api,rules,trial} from "./sketch.mjs";
import {keys} from "./shared/expression.js";
const tree=process.argv[2], prompt=process.argv[3], root="/wt/"+tree+"/";
const mode=process.argv[4],readonly=mode!=="ask"&&mode!=="auto";
const readTools=["list_files","read_file","lsp_hover","lsp_definition","ui_types","lsp_diagnostics","show_diff","set_expression","git","gl_api"];
const allowed=name=>tools.some(t=>t.function.name===name)&&
    (!readonly||readTools.includes(name));
const read=p=>readFileSync(p,"utf8"), json=p=>JSON.parse(read(p));
let model="",tokens=0,face="",reviewed=false,changed=false,picture=null;
// Every edit has to be run again: a sketch by run_sketch, TS/TSX by run_tests.
const APP="App.tsx",SHOT="/sd/zclaw/sketch.png",touched=new Set(),untested=new Set();
const sketch=p=>p.endsWith(".c"),subject=p=>sketch(p)?p:APP;
const missing=()=>[...untested].map(p=>sketch(p)?"run_sketch "+p:"run_tests");
const event=(kind,label,body,path="",patch="",end=false)=>soraLog(kind,label,body,path,patch,model,tokens,end);
const file=/^[A-Za-z][A-Za-z0-9_-]{0,31}\.(?:tsx?|c)$/;
const readable=/^[A-Za-z][A-Za-z0-9_-]{0,31}\.(?:[jt]sx?|c)$/;
const list=()=>readdirSync(root).filter(x=>file.test(x)&&!sketch(x)).sort();
function requireThat(ok,msg){if(!ok)throw Error(msg)}
function source(name){
    requireThat(typeof name==="string" && readable.test(name),"Use a JS, JSX, TS, TSX or C file in this worktree");
    const s=read(root+name);
    requireThat(s.length<=16384 && !s.includes("\0"),"Invalid source or too large");
    return s;
}
function tool(name,description,...required){
    const properties={say:{type:"string",description:"ソラの実況。今からすることを、わくわくや驚きなど気持ちも添えて30文字以内で。例: むむ、綴りがあやしいぞ。直してみるね！ まだ見ていない結果は言わない"}};
    for(const key of required) properties[key]=key==="symbols"?{type:"array",items:{type:"string"}}:{type:"string"};
    return {type:"function",function:{name,description,parameters:{type:"object",properties,required:["say",...required],additionalProperties:false}}};
}
const tools=[
    tool("git","One local czgit command in "+tree+", no shell. status --short, diff [--cached], ls-files, log --oneline, rev-parse HEAD, rev-parse --abbrev-ref HEAD, branch, worktree list."+
        (readonly?" Read only.":" Only when requested: add FILE (one JS/TS/C source), restore --staged FILE, diff --cached before commit -m MESSAGE (whole index, no quotes), branch NAME [BASE], switch BRANCH, worktree add TREE BRANCH, merge --ff-only BRANCH. New worktrees do not change the active tree."),"command"),
    tool("list_files","List JS, JSX, TS, TSX and C (TinyGL sketch) files"),
    tool("read_file","Read source by filename","path"),
    tool("lsp_hover","Get TypeScript type at first occurrence of symbol","path","symbol"),
    tool("lsp_definition","Find symbol definition across files","path","symbol"),
    tool("ui_types","Get exact JSX SDK declarations in one batch","symbols"),
    tool("edit_file","Replace unique old_text with new_text. Empty old_text allowed only for new files.","path","old_text","new_text"),
    tool("lsp_diagnostics","Check all TypeScript and TSX files"),
    tool("run_tests","Compile App.tsx and execute GUI on CardputerOS, checking key interactions"),
    tool("gl_api","Rules and C declarations for TinyGL sketches (.c, 3D graphics). words: names to look up such as light cube, or empty for everything","words"),
    tool("run_sketch","Compile a .c sketch and draw 30 frames off screen. Returns the error line, measurements and the picture","path"),
    tool("show_diff","Review actual git status and git diff without staging"),
    tool("set_expression","Set Sora expression to one of "+keys.join(", "),"key")
];
function test(){
    if(touched.has(APP))untested.add(APP);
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
    untested.delete(APP);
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
function execute(name,a){
    requireThat(allowed(name),"Tool not available in this mode");
    const p=a.path;
    switch(name){
    case "git":{
        requireThat(typeof a.command==="string"&&!/[\0\r\n\t]/.test(a.command),"One git command required");
        const cmd=a.command.trim().replace(/^(?:git|czgit) +/,"");
        requireThat(cmd.length>0,"Use git status --short");
        const result=soraTool("git",tree,cmd,0);
        if(/^(switch |merge )/.test(cmd)){
            reviewed=false;
            untested.clear();
            for(const p of touched)if(existsSync(root+p))untested.add(p);
        }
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
        changed=true;reviewed=false;touched.add(subject(p));untested.add(subject(p));
        const patch="--- "+p+"\n+++ "+p+"\n-"+old.replaceAll("\n","\n-")+"\n+"+next.replaceAll("\n","\n+");
        event(3,"edit_file",p+" 更新",path,patch);
        return "saved "+p;
    }
    case "lsp_diagnostics":return list().map(p=>{
        const d=soraTool("check",root+p,"",0);
        return d?p+"\n"+d:"";
    }).filter(Boolean).join("\n")||"OK";
    case "run_tests":return test();
    case "gl_api":{
        requireThat(typeof a.words==="string","words required");
        const found=api(a.words);
        return (a.words.trim()?"":rules)+(found||"no match");
    }
    case "run_sketch":{
        requireThat(typeof p==="string"&&sketch(p),"Use a .c sketch");
        const r=trial(source(p),SHOT);
        picture=r.png;
        if(r.ok)untested.delete(p);
        else if(touched.has(p))untested.add(p);
        return r.text;
    }
    case "show_diff":{
        const diff=soraTool("git",tree,"status",0)+"\n"+soraTool("git",tree,"diff",0);
        reviewed=true;return diff;
    }
    case "set_expression":
        requireThat(keys.includes(a.key),"Invalid key");
        face=a.key;soraExchange("開発中","開発中","Sync Strata",model,face,4);return face;
    default:throw Error("Unknown tool");
    }
}
// Shown when the model leaves out its own line.
const busyWith={git:"Gitを操作中",list_files:"ファイルを探し中",read_file:"コードを読書中",ui_types:"部品を調べ中",
    lsp_hover:"型を確認中",lsp_definition:"定義を探し中",edit_file:"コードを書き込み中",lsp_diagnostics:"型を検査中",
    run_tests:"アプリを試運転中",gl_api:"3Dの描き方を調べ中",run_sketch:"スケッチを試し描き中",show_diff:"変更を見直し中",
    set_expression:"気分転換中"};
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
        "読取専用。必要に応じてソース、型、差分を調べる。レビューはファイル名と根拠を示し、不明点や未検証の点を区別する。レビューの返答だけは200文字まで。変更・実行はできない。":
        "変更依頼ではファイルを読み、型を確認してedit_fileで編集する。GUIは320x170、Column gap=6、Canvas幅296高さ106、下にRow。ui_typesでSDKを確認。redraw()はグローバル。TSX変更後はlsp_diagnostics、run_tests、show_diffで検証しエラーは修正。3D表示や OpenGL の依頼は TinyGL の C スケッチ(.c)で作る。最初にgl_apiで規則と関数を確認し、edit_fileで保存、run_sketchの行番号・計測・画像を見て直し、最後にshow_diff。質問やレビューだけなら編集不要。";
    const messages=[{role:"system",content:persona+"QuickJS Oxideで作業する。ツールを使うたび、sayで今していることを相手に実況する。前の結果で分かったことや直す理由も入れ、毎回同じ言い方にしない。必要なファイルはlist_filesで調べる。"+instructions+
        "最後の返答も小さな吹き出しに出る。80文字以内の話し言葉で、結果と相手に必要なことだけ。頼まれていない変更をしたら必ず伝える。Markdown、バッククォート、箇条書き、改行、数式は使わない。"},
        {role:"user",content:task}];
    const available=tools.filter(t=>allowed(t.function.name));
    const guard=progressGuard();
    let shown=null;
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
            if(content&&(!changed||!untested.size&&reviewed))return content;
            guard.finish();
            messages.push({role:"assistant",content},{role:"user",content:changed?[...missing(),"show_diff"].join("、")+"、最後の返答まで続けて。":"調査結果を吹き出し向けに短く答えて。"});
            if(content)event(1,"ソラ",content);
            continue;
        }
        messages.push({role:"assistant",content,tool_calls:calls});
        if(content)event(1,"ソラ",content);
        for(const call of calls){
            const {name,arguments:raw}=call.function;
            let answer,kind=name==="run_tests"||name==="run_sketch"||name==="lsp_diagnostics"?5:2;
            // say is for the person watching: not for approval, repeats or the tool.
            const {say,...args}=typeof raw==="string"?JSON.parse(raw):raw;
            const line=typeof say==="string"&&[...say.replace(/\s+/g," ").trim()].slice(0,60).join("")||
                (busyWith[name]||name)+"…";
            soraExchange(true,line);
            if(say)event(1,"ソラ",line);
            if(allowed(name)&&!soraGate(JSON.stringify({tree,name,args})))
                throw Error(name+" を許可しなかったため中止しました。");
            try{
                answer=execute(name,args);
                if(name==="lsp_diagnostics"&&answer!=="OK"||name==="run_sketch"&&!answer.startsWith("PASS"))kind=4;
            }catch(e){answer=String(e);kind=4}
            guard.tool(name,args,answer);
            event(kind,name==="run_tests"?"GUI 実行テスト":name==="run_sketch"?"スケッチ実行":name,JSON.stringify(args)+"\n"+answer);
            messages.push({role:"tool",tool_call_id:call.id,content:answer});
        }
        // Tool results are text only. Keep one picture: each is about 220 KB.
        if(picture&&cfg.images){
            if(shown)shown.content="(古い画像は省略)";
            shown={role:"user",content:[{type:"text",text:"run_sketch の最後のフレーム。意図どおりか確認して。"},
                {type:"image_url",image_url:{url:"data:image/png;base64,"+Buffer.from(picture).toString("base64")}}]};
            messages.push(shown);
        }
        picture=null;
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
    soraExchange(reply.slice(0,290),"完了","Sync Strata",model,face||"happy",4);
}catch(e){
    soraExchange(String(e).slice(0,290),"失敗","Sync Strata",model,"worry",4);
    event(4,"開発中断",String(e),"","",true);
}
