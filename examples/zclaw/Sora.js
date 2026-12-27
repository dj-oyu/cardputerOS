import avatar_sora from "./characters/avatar_sora.js";
import avatar_fox from "./characters/avatar_fox.js";
import avatar_jelly from "./characters/avatar_jelly.js";
import avatar_rabbit from "./characters/avatar_rabbit.js";
import avatar_denjiro from "./characters/avatar_denjiro.js";
import avatar_bon from "./characters/avatar_bon.js";
import avatar_cat from "./characters/avatar_cat.js";
import {initStage,pill,rect,target} from "./shared/draw.js";
import {art,bindRig,portrait} from "./shared/motion.js";
import {configureSky,fallbackClock,updateLight} from "./shared/city.js";
import {createExpressionControl,keys} from "./shared/expression.js";
const expression=createExpressionControl();

const h=UI.createElement;
initStage();
const scenes=[avatar_sora,avatar_fox,avatar_jelly,avatar_rabbit,avatar_denjiro,avatar_bon,avatar_cat];
let Sora=scenes[typeof soraSkin==="number"?soraSkin:0]||avatar_sora;
let lastMinute=updateLight();
if(Sora.chatBackdrop)Sora.backdrop=Sora.chatBackdrop;
bindRig(Sora);
if(Sora.parts&&!art){Sora=avatar_sora;bindRig(Sora)}
if(Sora.parts&&!art)throw Error("Missing Sora layers");
let draft=soraDraft, pages=[], page=0, speaking=0, busy=false, painted=false;
let file="",lastFace="calm";
let live="",turned=0;
let pending=null,review=null,reviewPage=0;
const modes=["review","ask","auto"],labels=["読取専用","毎回承認","すべて許可"];
let mode=0,tree="",choosing=false,workspace="",workspaceError=false,approval=null;
function switchMode(key){
    if(busy||pending||review||approval)return;
    if(key==="workspace"){
        choosing=!choosing;workspace=tree;workspaceError=false;
    }else if(!choosing){
        mode=(mode+1)%3;
        display(["読取専用。変更と実行はしません。","操作ごとに y / n で確認します。","編集・実行も自動で進めます。"][mode]);
    }
    redraw();
}
function selectTree(value){
    const name=value.trim();
    if(name&&!/^[A-Za-z0-9_-]{1,16}$/.test(name)){
        workspaceError=true;redraw();return;
    }
    tree=name;choosing=false;mode=0;
    display(tree?"/wt/"+tree:"作業先を解除しました");redraw();
}
const operations={git:"Git 操作",list_files:"一覧を取得",read_file:"ファイルを読む",ui_types:"SDKを参照",
    lsp_hover:"型を確認",lsp_definition:"定義を検索",edit_file:"ファイルを変更",
    lsp_diagnostics:"型検査",run_tests:"アプリを実行",gl_api:"TinyGLの関数を参照",run_sketch:"スケッチを実行",show_diff:"差分を取得",set_expression:"表情を変更"};
function checkGate(){
    const id=soraGate();
    if(id<=0){
        if(id<0)mode=-id-1;
        return false;
    }
    const raw=soraGate(id);
    if(!raw)return false;
    const ask=JSON.parse(raw);
    mode=1;
    const content=JSON.stringify(ask.args).replace(/[\u202a-\u202e\u2066-\u2069]/g,"?");
    const rows=[];let row="",width=0;
    for(const c of content){
        const w=c.charCodeAt(0)>127?2:1;
        if(width+w>36){rows.push(row);row="";width=0}
        row+=c;width+=w;
    }
    rows.push(row);
    approval={id,title:operations[ask.name]||ask.name,tree:ask.tree,rows,page:0};
    function watch(){
        if(approval?.id!==id)return;
        if(soraGate()===id)setTimeout(watch,1000);
        else{approval=null;update();redraw()}
    }
    setTimeout(watch,1000);
    return true;
}
function diffRows(sign,value){
    const rows=[];
    let line=sign+" ",width=2;
    const visible=JSON.stringify(value).slice(1,-1).replace(/\\"/g,'"');
    for(const ch of visible||"(削除)"){
        const n=ch.charCodeAt(0)>127?2:1;
        if(width+n>36){rows.push(line);line="  ";width=2}
        line+=ch;width+=n;
    }
    rows.push(line);
    return rows;
}

// Match the city balloon's three rows of 12 half-width cells.
function display(text){
    const lines=[];
    let line="",width=0;
    for(const word of text.trim().split(/\s+/)){
        const units=ch=>ch.charCodeAt(0)>127?2:1;
        if(width&&width+1+[...word].reduce((n,c)=>n+units(c),0)>12){
            lines.push(line);line="";width=0;
        }
        if(width){line+=" ";width++}
        for(const ch of word){
            if(width+units(ch)>12){lines.push(line);line="";width=0}
            line+=ch;
            width+=units(ch);
        }
    }
    if(line)lines.push(line);
    pages=[];
    for(let i=0;i<lines.length;i+=3)pages.push(lines.slice(i,i+3));
    page=0;
    showPage();
}
let caption;
function showPage(){
    caption=pages[page]||["何を作ろう？"];
    if(Sora===avatar_sora)configureSky({visible:true,balloon:caption.join(" ")});
    painted=false;
}
function overlay(ctx){
    target(ctx);
    fallbackClock(Sora.clockX);
    const x=Sora.homeX,edge=x<100?x+103:x;
    if(Sora===avatar_jelly || Sora===avatar_cat || Sora===avatar_denjiro){
        const rim=Sora===avatar_jelly?0xbda6ff:Sora===avatar_denjiro?0xffaa62:0x5eeac2;
        pill(x-1,28,106,57,8,rim);
        for(let i=-1;i<=7;i++)rect(edge+(x<100?-1:i-8),63+i,10-i,1,rim);
    }
    pill(x,29,104,55,7,0x0b1835);
    for(let i=0;i<7;i++)rect(edge+(x<100?0:i-7),63+i,8-i,1,0x0b1835);
    const top=29+Math.round((55-caption.length*16)/2);
    for(let i=0;i<caption.length;i++)
        ctx.drawLabel(caption[i],x+5,top+i*16,95,0xf6fbff,1);
}
function turnPage(step){
    page=Math.max(0,Math.min(pages.length-1,page+step));
    showPage();
    redraw();
}
// While Sora works, each tool call brings a line. Turn its pages by themselves.
function narrate(){
    const now=performance.now(),line=soraExchange(true)||"";
    if(line&&line!==live){
        display(line);
        speaking=now+1200;
    }else if(pages.length>1&&now-turned>2500){
        page=(page+1)%pages.length;
        showPage();
    }else return;
    live=line;turned=now;
    return true;
}
function update(){
    const text=soraExchange();
    if(text===null&&checkGate()){busy=true;return true}
    if(busy&&text===null)return narrate();
    if(busy){mode=0;speaking=performance.now()+1900}
    busy=text===null;
    file=soraExchange(false);
    const raw=busy?null:soraProposal();
    review=null;reviewPage=0;
    if(raw){
        const {line,before,after}=JSON.parse(raw);
        review={line,rows:[...diffRows("-",before),...diffRows("+",after)]};
    }
    const face=busy?null:soraExchange(0);
    if(busy)expression.call(Sora,{key:"think",seconds:60},performance.now());
    else if(face&&keys.includes(face.key)&&face.seconds>=.25){
        expression.call(Sora,{key:face.key,seconds:face.seconds},performance.now());
    }
    else expression.reset(Sora);
    live="";
    display(busy?"考え中…":text||(Sora===avatar_sora?"何を作ろう？":(globalThis.soraName||Sora.name||Sora.id)+" 何を作ろう？"));
    if(busy)narrate();
    return true;
}
update();
tree=/^\/wt\/([A-Za-z0-9_-]{1,16})\//.exec(file)?.[1]||"";
function animate(ctx,now){
    if(busy&&update())setTimeout(redraw,0);
    if(!busy){
        const key=expression.update(Sora,performance.now());
        if(key!==lastFace){painted=false;lastFace=key}
        if(soraExchange(true))speaking=performance.now()+250; // her voice is heard
    }
    const minute=updateLight();
    if(!soraMotion&&painted&&lastMinute===minute)return;
    lastMinute=minute;
    if(Sora===avatar_cat)avatar_cat.exchange(busy,performance.now()<speaking);
    portrait(Sora,ctx,soraMotion?now*.001:1,soraMotion&&performance.now()<speaking?3:0);
    if(Sora!==avatar_sora)overlay(ctx);
    painted=true;
}
function change(value){
    soraExchange(value);
    draft=value;
    redraw();
}
function answer(yes){
    if(approval){
        const id=approval.id;
        approval=null;
        soraGate(id,yes);
        update();redraw();return;
    }
    if(busy)return;
    if(review){
        if(yes&&(reviewPage+1)*4<review.rows.length)return;
        if(!soraProposal(yes)){review.error=true;redraw();return}
    }else if(pending){
        const request=pending;
        pending=null;
        if(!yes){
            display("送信を取り消したよ。");
            change("");return;
        }
        if(!send(request))return;
    }else return;
    update();
    change("");
}
function send(request){
    const ok=request.kind==="create"?soraExchange(request.text,true):
        soraExchange(request.text,true,request.kind,request.target);
    if(!ok){display("送信できません");redraw()}
    return ok;
}
// The user cannot see what Sora sees: an empty Enter plays the finished sketch.
const playable=()=>!busy&&file.endsWith(".c")&&typeof soraPlay==="function";
function submit(value){
    let q=value.trim();
    if(busy||pending||review||approval)return;
    if(!q){if(playable()){change("");soraPlay()}return}
    if(q==="?"||q==="/help"||q==="/"){
        display("Shift+Tab 権限 Ctrl+W 作業先 Ctrl+H 履歴 Ctrl+K 差分 Ctrl+O 編集 F5 スケッチを再生 Esc 停止・取消 /clear 会話をリセット");
        change("");return;
    }
    if(q==="/clear" && typeof soraNewChat==="function"){
        display(soraNewChat()?"会話をリセットしました。履歴は残ります。":"処理中です");
        change("");return;
    }
    // Old single-file examples still require the selected permission.
    if(q.startsWith("/new ")){
        if(!tree){display("Ctrl+W で作業先を選んでね。");redraw();return}
        q="/make "+tree+" "+q.slice(5);
    }
    const create=/^\/(?:make|jsx|hono) +/.test(q);
    const propose=q.startsWith("/edit ");
    if(create||propose){
        if(mode===0){display("読取専用です。Shift+Tab で変更");redraw();return}
        if(propose&&!file.startsWith("/wt/")){display("先にファイルを開いてね。");redraw();return}
        const request=propose?{kind:"propose",text:q.slice(6),target:file}:
            {kind:"create",text:q,target:"/wt/"+q.split(/\s+/)[1]};
        if(mode===1){
            pending=request;
            display(propose?"全文をAIに送信しますか？":"作業先にファイルを作りますか？");
            redraw();return;
        }
        if(!send(request))return;
    }else if(q.startsWith("/")&&!/^\/git(?: |$)/.test(q)){
        display("使い方は ? で確認してね。");redraw();return;
    }else if(tree&&!q.startsWith("/")){
        if(!send({kind:modes[mode],target:tree,text:q}))return;
    }else if(!soraExchange(q,true)){
        display("送信できません");redraw();return;
    }
    update();
    change("");
}
function inputGuide(){
    switch (UI.inputMode?.()) {
        case "candidate": return "Space 次候補  x 前候補  Enter 確定";
        case "reading": return "Space 変換  Enter 確定  Esc 取消";
        case "romaji": return "Enter 確定  Esc 取消";
        case "hiragana": return "q カナ  l 英数  Shift 変換  Enter 送信";
        case "katakana": return "q かな  l 英数  Shift 変換  Enter 送信";
        default: {
            // 38 columns at 8 px. Keep both shortcuts and the worktree suffix.
            const name=tree.length>11?tree.slice(0,5)+"..."+tree.slice(-3):tree;
            return "Shift+Tab "+labels[mode]+"  Ctrl+W "+(name||"作業先");
        }
    }
}
export default function App(){
    if(approval){
        const a=approval,total=Math.ceil(a.rows.length/4);
        return h(Column,{gap:2},
            h(Text,{size:16,color:0x65eed0},"毎回承認  "+a.title),
            h(Text,{size:16},"/wt/"+a.tree+"  "+(a.page+1)+"/"+total),
            ...a.rows.slice(a.page*4,a.page*4+4).map(row=>h(Text,{size:16},row)),
            h(Text,{size:16,color:0xfff0bd},"結果をAIに送ります。許可しますか？"),
            h(UI.Confirm,{label:(total>1?"← → 詳細  ":"")+"y 許可  n 中止",onAnswer:answer,
                onPage:step=>{a.page=Math.max(0,Math.min(total-1,a.page+step));redraw()}}));
    }
    if(review){
        const total=Math.ceil(review.rows.length/4);
        const last=reviewPage+1===total;
        const label=last?(total>1?"← 前  ":"")+"y 保存  n 破棄":"← → ページ  n 破棄";
        return h(Column,{gap:2},
            h(Text,{size:16,color:0x65eed0},"修正案 L"+review.line+"  "+(reviewPage+1)+"/"+total),
            h(Text,{size:16},file),
            ...review.rows.slice(reviewPage*4,reviewPage*4+4).map(row=>
                h(Text,{size:16,color:row.startsWith("-")?0xff948e:0x65eed0},row)),
            h(Text,{size:16,color:0xfff0bd},review.error?"処理失敗。もう一度選択":last?"この変更を保存しますか？":"最後まで確認してね。"),
            h(UI.Confirm,{label,onAnswer:answer,onPage:step=>{
                reviewPage=Math.max(0,Math.min(total-1,reviewPage+step));
                redraw();
            }}));
    }
    const sketch=playable();
    const hint=busy?"Esc 取り消し  Tab ホーム":pages.length>1?"← →  "+(page+1)+"/"+pages.length+(sketch?"  Enter で再生":"  続きを読む"):
        sketch?"Enter で再生  Ctrl+O 編集":file?"Ctrl+O 編集  Ctrl+K 差分  Ctrl+H 履歴":
            (soraIme?soraIme+" 日本語  ":"")+"Enter 送信  ? 使い方";
    if(choosing)return h(Column,{gap:2},
        h(Text,{size:16,color:0x65eed0},"作業先  /wt/"),
        h(Text,{size:16},workspaceError?"英数字と _ - で16文字まで":"既存の作業名を英数字等で入力"),
        h(Text,{size:16},"ソースや差分をAIに送信します"),
        h(Text,{size:16},"空欄で解除  Ctrl+W で戻る"),
        h(Input,{value:workspace,placeholder:"例 radio",maxLength:16,
            onChange:v=>{workspace=v;redraw()},onMode:switchMode,onSubmit:selectTree}));
    return h(Column,{gap:1},
        h(Canvas,{width:304,height:108,onFrame:animate,fps:soraMotion?globalThis.soraFps||15:15}),
        h(Text,{color:0xfff0bd,size:16},pending?pending.target:inputGuide()),
        pending?h(UI.Confirm,{label:pending.kind==="create"?"y 作成  n 取消":"y 全文を送信  n 取消",onAnswer:answer}):
            h(Input,{value:draft,placeholder:hint,maxLength:96,onChange:change,onSubmit:submit,
                onMode:switchMode,onPage:pages.length>1?turnPage:undefined}));
}
