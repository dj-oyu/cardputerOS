import Sora from "./characters/B1.js";
import {initStage} from "./shared/draw.js";
import {art,bindRig,portrait} from "./shared/motion.js";
import {configureSky} from "./shared/city.js";
import {createExpressionControl,keys} from "./shared/expression.js";
const expression=createExpressionControl();

const h=UI.createElement;
initStage();
bindRig(Sora);
if(!art)throw Error("Missing Sora layers");
let draft=soraDraft, pages=[], page=0, speaking=0, busy=false, painted=false;
let file="",lastFace="calm";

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
    for(let i=0;i<lines.length;i+=3)pages.push(lines.slice(i,i+3).join(" "));
    page=0;
    showPage();
}
function showPage(){
    configureSky({visible:true,balloon:pages[page]||"何を作ろう？"});
    painted=false;
}
function update(){
    const text=soraExchange();
    if(busy&&text===null)return;
    if(busy)speaking=performance.now()+1900;
    busy=text===null;
    file=soraExchange(false);
    const face=busy?null:soraExchange(0);
    if(busy)expression.call(Sora,{key:"think",seconds:60},performance.now());
    else if(face&&keys.includes(face.key)&&face.seconds>=.25)expression.call(Sora,face,performance.now());
    else expression.reset(Sora);
    display(busy?"考え中…":text||"何を作ろう？");
    return true;
}
update();
function animate(ctx,now){
    if(busy&&update())setTimeout(redraw,0);
    if(!busy){
        const key=expression.update(Sora,performance.now());
        if(key!==lastFace){painted=false;lastFace=key}
    }
    if(!soraMotion&&painted)return;
    portrait(Sora,ctx,soraMotion?now*.001:1,soraMotion&&performance.now()<speaking?3:0);
    painted=true;
}
function change(value){
    soraExchange(value);
    draft=value;
    redraw();
}
function submit(value){
    let q=value.trim();
    if(!q||busy)return;
    if(q==="/make"||q==="/help"){
        display("/jsx 作業名 アプリ名 指示 /hono 作業名 アプリ名 指示 /git 状態確認 /make 作業名 アプリ名 指示 /new アプリ名 指示");
    }else if(q==="/next"||q==="/prev"){
        page=(page+(q==="/next"?1:-1)+pages.length)%pages.length;
        showPage();
    }else{
        if(q.startsWith("/new ")){
            const tree=/^\/wt\/([A-Za-z][A-Za-z0-9_-]{0,15})\//.exec(file);
            if(!tree){display("先に作業用のファイルを開いてね");redraw();return}
            q="/make "+tree[1]+" "+q.slice(5);
        }
        if(!soraExchange(q,true)){display("送信できません");redraw();return}
        update();
    }
    change("");
}
export default function App(){
    const hint=pages.length>1?(page+1)+"/"+pages.length+"  /next /prev":
        file?"Ctrl+O 編集  Ctrl+K 差分  Tab 戻る":"ソラに質問   /help   Tab 戻る";
    return h(Column,{gap:1},
        h(Canvas,{width:304,height:108,onFrame:animate,fps:15}),
        h(Text,{color:0xfff0bd,size:16},file||((soraIme?soraIme+" 日本語    ":"")+"Enter 送信")),
        h(Input,{value:draft,placeholder:hint,maxLength:96,onChange:change,onSubmit:submit}));
}
