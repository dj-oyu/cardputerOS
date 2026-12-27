import {config} from "./inference.mjs";
import {bg,cache,initStage,pill,rect,target,text as smallText} from "./shared/draw.js";
import {art,bindRig,portrait} from "./shared/motion.js";
import {fallbackClock,updateLight} from "./shared/clock.js";
import {createExpressionControl,keys} from "./shared/expression.js";
const expression=createExpressionControl();

const h=UI.createElement;
let avatar,lastMinute,externalRequest;
let draft=zclawDraft, caption=[], scrollY=0, goal=0, speaking=0, busy=false, painted=false;
let file="",lastFace="calm";
let live="",nextScroll=0;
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
        workspaceError="英数字と _ - で16文字まで";redraw();return;
    }
    if(!zclawGate("workspace",name)){
        workspaceError="作業先を確認できません";redraw();return;
    }
    file=zclawExchange(false);
    tree=name;choosing=false;mode=0;
    display(tree?"/wt/"+tree:"作業先を解除しました");redraw();
}
const operations={git:"Git 操作",list_files:"一覧を取得",read_file:"ファイルを読む",ui_types:"SDKを参照",
    lsp_hover:"型を確認",lsp_definition:"定義を検索",edit_file:"ファイルを変更",
    lsp_diagnostics:"型検査",node_test:"node --test 実行",run_tests:"アプリを実行",gl_api:"TinyGLの関数を参照",run_sketch:"スケッチを実行",show_diff:"差分を取得",set_expression:"表情を変更"};
function checkGate(){
    const id=zclawGate();
    if(id<=0){
        if(id<0)mode=-id-1;
        return false;
    }
    const raw=zclawGate(id);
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
        if(zclawGate()===id)setTimeout(watch,1000);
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

// drawLabel at zoom 1 uses Proggy Clean (7px), with Japanese glyphs
// from ja12 (12px). Reserve the wider advance for other fallbacks.
const captionWidth=96;
function captionAdvance(ch){return ch.codePointAt(0)<=255?7:12}
function display(text){
    const lines=[];
    let line="",width=0;
    for(const word of text.trim().split(/\s+/)){
        if(width){
            let wordWidth=0;
            for(const ch of word)wordWidth+=captionAdvance(ch);
            if(wordWidth<=captionWidth&&width+7+wordWidth>captionWidth){
                lines.push(line);line="";width=0;
            }else if(width+7+captionAdvance(word[0])<=captionWidth){
                line+=" ";width+=7;
            }else{
                lines.push(line);line="";width=0;
            }
        }
        for(const ch of word){
            const advance=captionAdvance(ch);
            if(width+advance>captionWidth){lines.push(line);line="";width=0}
            line+=ch;
            width+=advance;
        }
    }
    if(line)lines.push(line);
    caption=lines.length?lines:["何を作ろう？"];
    scrollY=goal=0;
    nextScroll=caption.length>3?performance.now()+1800:0;
    painted=false;
}
function slide(now){
    if(!nextScroll||now<nextScroll)return;
    const end=(caption.length-3)*16;
    if(scrollY===end){
        scrollY=goal=0;
        nextScroll=now+1800;
    }else{
        if(scrollY===goal)goal+=16;
        scrollY=zclawMotion?Math.min(scrollY+2,goal):goal;
        nextScroll=now+(scrollY<goal?40:scrollY===end?2500:1300);
    }
    painted=false;
}
function scrollReply(step){
    nextScroll=0;
    scrollY=goal=Math.max(0,Math.min(caption.length-3,Math.floor(scrollY/16)+step))*16;
    painted=false;
}
const hud=[];
// One half-size, premultiplied sprite. Feather toward the face, no frame.
const hudShade=new ArrayBuffer(4+40*48*4);
function prepareShade(){
    const pixels=new Uint8Array(hudShade);
    pixels[0]=40; pixels[2]=48;
    for(let y=0;y<48;y++)for(let x=0;x<40;x++){
        const edge=avatar.homeX<100?x:39-x;
        const f=Math.max(0,Math.min(1,edge/10,y/6,(47-y)/6));
        const a=Math.round(100*f*f*(3-2*f));
        const i=4+4*(y*40+x);
        pixels[i]=a>>3;
        pixels[i+1]=a>>4;
        pixels[i+2]=a>>5;
        pixels[i+3]=a;
    }
}
let settingsRows=0,refreshPending=false;
function compactTokens(n){
    if(n<1000)return String(n);
    let unit=0;
    while(n>=999.5&&unit<4){n/=1000;unit++}
    return (n<9.95?n.toFixed(1):String(Math.round(n)))+" KMGT"[unit];
}
function refreshUsage(){
    if(refreshPending)return;
    refreshPending=true;
    setTimeout(()=>{
        refreshPending=false;
        if(busy)return;
        const data=zclawGate("windows");
        hud.length=settingsRows;
        painted=false;
        if(!data)return;
        const values=JSON.parse(data);
        let y=42;
        function add(label,color){
            hud.push({label,color,y,small:true});
            y+=9;
        }
        add("  IN   OUT",0x95d2ff);
        for(const i of [0,4]){
            const missing=values[i+3]>0;
            const field=n=>(missing&&!values[i+2]?"--":compactTokens(n)).padStart(4);
            add((i?"1W":"24H")+(missing?"*":""),0x65eed0);
            add(field(values[i])+"  "+field(values[i+1]),0xffffff);
        }
    },0);
}
function idleSettings(){
    prepareShade();
    hud.length=0;
    let y=3;
    function row(label,color){
        const small=/^[a-z0-9 ._+:/()-]+$/i.test(label);
        hud.push({label:small?label.toUpperCase():label,color,small,y});
        y+=small?9:16;
    }
    try{
        const cfg=config();
        if(!cfg.model)throw Error();
        const name=String(cfg.name||"").trim().replace(/^Sync Strata$/i,"SyncStrata");
        if(name&&name.length<=10&&/^[a-z0-9 ._+:/()-]+$/i.test(name))row(name,0x95d2ff);
        let model=String(cfg.model).trim().replace(/[\r\n\t]/g," ");
        const limit=name&&hud.length?2:3;
        for(let i=0;model&&i<limit;i++){
            let size=Math.min(model.length,10);
            if(model.length>10){
                const part=model.slice(0,10);
                const cut=Math.max(part.lastIndexOf("-"),part.lastIndexOf("/"));
                if(i===limit-1){row(part.slice(0,8)+"..",0xffffff);break}
                if(cut>=3&&model.length-cut-1<=(limit-i-1)*10)size=cut+1;
            }
            row(model.slice(0,size),0xffffff);
            model=model.slice(size);
        }
        row(cfg.images?"IMAGE ON":"IMAGE OFF",cfg.images?0x65eed0:0xffcf98);
    }catch{
        row("未設定",0xffcf98);
    }
    settingsRows=hud.length;
}
function overlay(ctx){
    target(ctx);
    fallbackClock(avatar.clockX);
    if(!busy&&!pending&&!approval&&!review){
        // Ten 6px cells and a 1px shadow, mirrored inside the 304px canvas.
        const left=avatar.homeX<100?243:1,top=17;
        ctx.drawSprite(hudShade,avatar.homeX<100?264:40,60,80,96);
        for(let i=0;i<hud.length;i++){
            const {label,color,small,y}=hud[i];
            if(small){
                smallText(left+1,top+y+3,label,0x061127);
                smallText(left,top+y+2,label,color);
            }else{
                ctx.drawLabel(label,left+1,top+y+1,64,0x061127,1);
                ctx.drawLabel(label,left,top+y,64,color,1);
            }
        }
    }
    const x=avatar.homeX,edge=x<100?x+103:x;
    const rim=avatar.captionRim;
    if(rim){
        pill(x-1,28,106,57,8,rim);
        for(let i=-1;i<=7;i++)rect(edge+(x<100?-1:i-8),63+i,10-i,1,rim);
    }
    pill(x,29,104,55,7,0x0b1835);
    for(let i=0;i<7;i++)rect(edge+(x<100?0:i-7),63+i,8-i,1,0x0b1835);
    const top=29+Math.round((55-Math.min(3,caption.length)*16)/2);
    for(let i=scrollY>>4;i<caption.length;i++){
        const dy=16*i-scrollY;
        if(dy>=48)break;
        if(dy>=0&&dy<=32)ctx.drawLabel(caption[i],x+4,top+dy,captionWidth,0xf6fbff,1);
        else{
            // FrameContext has no clip stack. Crop just the entering/leaving row.
            const cut=Math.max(0,-dy);
            bg.fillRect(0,154,captionWidth,16,0x0b1835);
            bg.drawLabel(caption[i],0,154,captionWidth,0xf6fbff,1);
            ctx.drawImage(cache,x+4,top+dy+cut,0,154+cut,captionWidth,Math.min(16-cut,48-dy));
        }
    }
    if(caption.length>3){
        const h=Math.max(5,Math.round(144/caption.length));
        rect(x+101,top+Math.round((48-h)*scrollY/((caption.length-3)*16)),2,h,0x5096ae);
    }
}
function narrate(){
    const line=zclawExchange(true)||"";
    if(!line||line===live)return;
    live=line;
    display(line);
    speaking=performance.now()+1200;
    return true;
}
function update(){
    const text=zclawExchange();
    if(text===null&&checkGate()){busy=true;return true}
    if(busy&&text===null)return narrate();
    if(busy){mode=0;speaking=performance.now()+1900}
    busy=text===null;
    if(!busy)refreshUsage();
    file=zclawExchange(false);
    const raw=busy?null:zclawProposal();
    review=null;reviewPage=0;
    if(raw){
        const {line,before,after}=JSON.parse(raw);
        review={line,rows:[...diffRows("-",before),...diffRows("+",after)]};
    }
    const face=busy?null:zclawExchange(0);
    if(busy)expression.call(avatar,{key:"think",seconds:60},performance.now());
    else if(face&&keys.includes(face.key)&&face.seconds>=.25){
        expression.call(avatar,{key:face.key,seconds:face.seconds},performance.now());
    }
    else expression.reset(avatar);
    live="";
    display(busy?"考え中…":text||"");
    if(busy)narrate();
    return true;
}
// Each entry imports a single character and mounts it once in its own VM.
export function mount(character){
    avatar=character;
    idleSettings();
    initStage();
    lastMinute=updateLight();
    if(avatar.chatBackdrop)avatar.backdrop=avatar.chatBackdrop;
    bindRig(avatar);
    if(avatar.parts&&!art)throw Error("Missing layers for "+avatar.id);
    externalRequest=zclawGate("request");
    update();
    tree=/^\/wt\/([A-Za-z0-9_-]{1,16})\//.exec(file)?.[1]||"";
    return App;
}
function animate(ctx,now){
    // Observe external requests even when they finish between two frames.
    // A scalar avoids allocating a copy of the reply on every idle frame.
    const request=zclawGate("request");
    if(request!==externalRequest){
        externalRequest=request;
        update();
        tree=/^\/wt\/([A-Za-z0-9_-]{1,16})\//.exec(file)?.[1]||"";
        setTimeout(redraw,0);
    }else if(busy&&update())setTimeout(redraw,0);
    if(!busy){
        const key=expression.update(avatar,performance.now());
        if(key!==lastFace){painted=false;lastFace=key}
        if(zclawExchange(true))speaking=performance.now()+250; // her voice is heard
    }
    slide(performance.now());
    const minute=updateLight();
    if(!busy&&minute!==lastMinute)refreshUsage();
    if(!zclawMotion&&painted&&lastMinute===minute)return;
    lastMinute=minute;
    if(avatar.exchange)avatar.exchange(busy,performance.now()<speaking);
    portrait(avatar,ctx,zclawMotion?now*.001:1,zclawMotion&&performance.now()<speaking?3:0);
    overlay(ctx);
    painted=true;
}
function change(value){
    zclawExchange(value);
    draft=value;
    redraw();
}
function answer(yes){
    if(approval){
        const id=approval.id;
        approval=null;
        zclawGate(id,yes);
        update();redraw();return;
    }
    if(busy)return;
    if(review){
        if(yes&&(reviewPage+1)*4<review.rows.length)return;
        if(!zclawProposal(yes)){review.error=true;redraw();return}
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
    const ok=request.kind==="create"?zclawExchange(request.text,true):
        zclawExchange(request.text,true,request.kind,request.target);
    if(!ok){display("送信できません");redraw()}
    return ok;
}
// The user cannot see what ZClaw sees: an empty Enter plays the finished sketch.
const playable=()=>!busy&&file.endsWith(".c")&&typeof zclawPlay==="function";
function submit(value){
    let q=value.trim();
    if(busy||pending||review||approval)return;
    if(!q){if(playable()){change("");zclawPlay()}return}
    if(q==="?"||q==="/help"||q==="/"){
        display("上下 返信を読む（Fn+F/X） Tab ホーム Ctrl+J 日本語 Enter 確定・送信 Shift+Tab 権限 Ctrl+W 作業先 y/n 承認・拒否 Ctrl+H 履歴 Ctrl+K 差分 Ctrl+O 編集 F5 再生 Esc 画像を閉じる・停止 /clear 会話リセット");
        change("");return;
    }
    if(q==="/clear" && typeof zclawNewChat==="function"){
        if(zclawNewChat()){
            file=zclawExchange(false);mode=0;
            tree=/^\/wt\/([A-Za-z0-9_-]{1,16})\//.exec(file)?.[1]||"";
            display("会話をリセットしました。履歴は残ります。");
        }else display("処理中です");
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
        if(propose&&(!file.startsWith("/wt/")||file.endsWith("/"))){display("先にファイルを開いてね。");redraw();return}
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
    }else if(!zclawExchange(q,true)){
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
            if(busy)return "Esc 停止  Tab ホーム";
            // 38 columns at 8 px. Keep both shortcuts and the worktree suffix.
            const name=tree.length>11?tree.slice(0,5)+"..."+tree.slice(-3):tree;
            return "Shift+Tab "+labels[mode]+"  Ctrl+W "+(name||"作業先");
        }
    }
}
function App(){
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
    const hint=busy?(caption.length>3?"↑ ↓ スクロール":"処理中…"):caption.length>3?"↑ ↓ スクロール"+(sketch?"  Enter 再生":""):
        sketch?"Enter で再生  Ctrl+O 編集":file&&!file.endsWith("/")?"Ctrl+O 編集  Ctrl+K 差分  Ctrl+H 履歴":
            (zclawIme?zclawIme+" 日本語  ":"")+"Enter 送信  ? 使い方";
    if(choosing)return h(Column,{gap:2},
        h(Text,{size:16,color:0x65eed0},"作業先  /wt/"),
        h(Text,{size:16},workspaceError||"既存の作業名を英数字等で入力"),
        h(Text,{size:16},"ソースや差分をAIに送信します"),
        h(Text,{size:16},"空欄で解除  Ctrl+W で戻る"),
        h(Input,{value:workspace,placeholder:"例 radio",maxLength:16,
            onChange:v=>{workspace=v;redraw()},onMode:switchMode,onSubmit:selectTree}));
    return h(Column,{gap:1},
        h(Canvas,{width:304,height:108,onFrame:animate,fps:zclawMotion?globalThis.zclawFps||15:15}),
        h(Text,{color:0xfff0bd,size:16},pending?pending.target:inputGuide()),
        pending?h(UI.Confirm,{label:pending.kind==="create"?"y 作成  n 取消":"y 全文を送信  n 取消",onAnswer:answer}):
            h(Input,{value:draft,placeholder:hint,maxLength:96,onChange:change,onSubmit:submit,
                onMode:switchMode,onPage:caption.length>3?scrollReply:undefined}));
}
