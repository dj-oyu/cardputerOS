import {Surface,digits} from "./canvas.js";
import {initStage} from "../avatar/shared/draw.js";
import {art,bindRig,beginPose} from "../avatar/shared/motion.js";
import {skyline,configureSky} from "../avatar/shared/city.js";
import sora from "../avatar/characters/avatar_sora.js";
import mini,{chibis} from "../avatar/characters/Chibi.js";

const $=id=>document.getElementById(id);
const apps=[
    ["Files","#ffc054","M3 6h7l2 2h9v11H3Z","/sd/\n 📁  apps             12 items\n 📁  music             6 items\n 📁  projects          3 items\n 📄  README.md         1.2 KB"],
    ["Terminal","#344965","M5 5h14v14H5Z","CardputerOS  /  Terminal\n\n$ pwd\n/sd/projects\n$ ▋"],
    ["zcode","#327fe9","M9 6l-6 6 6 6m6-12 6 6-6 6","main.js                                 JavaScript\n\n  1    const name = 'Sora';\n  2    console.log('Hello, ' + name);\n  3    ▋"],
    ["zcgit","#ef7044","M7 5v14M17 5v3q0 5-10 5","main    ●────●────●\n\n7ff43b5   Add avatar_sora idle animation\n06bbffa   Share portrait rigs\ne30d9b6   Integrate zclaw with zcode"],
    ["Music","#ed548d","M9 17V6l10-2v11M9 10l10-2","♫  Night Walk\n\n   01:37  ━━━━━━━━●────────  03:24\n\n              ◀◀     ▶     ▶▶"],
    ["Settings","#7985e9","M4 7h16M4 16h16","Display                              75 %\nSound                                40 %\nKeyboard                             JP\nWi-Fi                                CardputerNet\nDate & time                          Auto"],
    ["System","#15a786","M3 12h4l3-7 4 14 3-7h4","Cardputer Zero\n\nCPU                 Cortex-A53\nMemory              512 MB\nDisplay             320 × 170"],
    ["Python","#3475b4","M5 7h14v5H5v5h14","Python  /  MicroPython\n\n>>> print('Hello, Sora!')\nHello, Sora!\n>>> ▋"],
    ["SSH","#785ece","M4 5h16v12H4ZM8 21h8","SSH Client\n\nHost  ────────────────────\nPort  22"],
    ["USB","#347daf","M12 21V3M8 7l4-4 4 4M5 10v3l7 4 7-4v-3","USB\n\nSerial                 Connected\nStorage                Off"]
];
let selected=2,start=0,mode="home",running=true,busy=false,unread=false,reply="準備できたよ！\n何を作ろう？",arrival=-10;
const history=[];
function icon(i){
    const [name,col,path]=apps[i];
    return '<svg viewBox="0 0 24 24" aria-hidden="true"><rect x="0" y="1" width="24" height="23" rx="5" fill="#18284f"/><rect width="24" height="22" rx="5" fill="'+col+'"/><path d="'+path+'" fill="'+(i===0?'#fff2a9':'none')+'" stroke="#fff" stroke-linecap="round" stroke-linejoin="round" stroke-width="2"/>'+
    (i===1?'<path d="M8 9l3 3-3 3m5 0h3" stroke="white" fill="none" stroke-width="2"/>':i===3||i===4||i===5?[[[7,5],[17,5],[7,18]],[[6,17],[16,15]],[[8,7],[16,16]]][i-3].map(([x,y])=>'<circle cx="'+x+'" cy="'+y+'" r="2.7" fill="white"/>').join(""):"")+'</svg>';
}
function choose(i){
    selected=(i+apps.length)%apps.length;
    start=Math.max(0,Math.min(selected-3,apps.length-7));
    $("count").textContent=String(selected+1).padStart(2,"0")+" / "+apps.length;
    $("list").replaceChildren();
    for(let n=start;n<start+7;n++){
        const row=document.createElement("button"),active=n===selected;
        row.className="row"+(active?" chosen":"");
        row.setAttribute("aria-pressed",active);
        row.innerHTML=(active?icon(n):'<span class="point"></span>')+apps[n][0]+(active?'<span class="arrow">›</span>':"");
        row.onclick=()=>n===selected?launch():choose(n);
        $("list").append(row);
    }
}
function launch(){
    $("appName").innerHTML=icon(selected)+apps[selected][0]+"　/　Preview";
    $("appContent").textContent=apps[selected][3];
    mode="app";update();
}
function update(){
    const chat=mode==="chat",app=mode==="app";
    $("chat").hidden=!chat;$("home").hidden=mode!=="home";$("app").hidden=!app;$("foot").hidden=chat;
    for(const id of ["prev","next","open"])$(id).hidden=app;
    $("unread").hidden=!unread;
    $("power").className=busy?"waiting":running?"":"off";
    $("power").setAttribute("aria-pressed",running);
    $("state").textContent=busy?"WORKING":running?"READY":"OFF";
    $("badge").textContent=unread?"NEW":busy?"•••":"";
    $("status").textContent=busy?"THINKING":"ZClaw";
    const msg=busy?"考え中…":!running?"おやすみ中。\nTab で起動":reply;
    $("reply").textContent=$("miniReply").textContent=msg;
    $("reply").scrollTop=0;
    $("toast").hidden=!app||!unread;
    $("toast").textContent="Sora  ›  "+msg;
    $("send").disabled=busy;
    $("prompt").placeholder=busy?"返信を待っています…":"ソラにメッセージを送る…";
    if(chat)$("prompt").focus({preventScroll:true});else $("prompt").blur();
}
function home(){mode="home";update()}
function talk(){
    if(mode==="chat")return home();
    if(!running)power();
    mode="chat";unread=false;update();
}
function power(){
    if(busy){$("note").textContent="返信を待っています。処理が終わると ZClaw を停止できます。";return}
    running=!running;unread=false;
    $("note").textContent=running?"ZClaw を起動しました。Tab でソラと話せます。":"ZClaw を停止しました。電源アイコンまたは Tab で再起動できます。";
    update();
}
function respond(q){
    if(/時間|時刻|何時|time/i.test(q))return "今は "+new Date().toLocaleTimeString("ja-JP",{hour:"2-digit",minute:"2-digit"})+" だよ。";
    if(/こんにちは|おはよう|こんばんは|hello|^hi/i.test(q))return "こんにちは！ ソラだよ。今日は何を作ろう？";
    if(/なまえ|名前|自己紹介|誰/.test(q))return "ソラだよ！ コードを書くときも、ここで一緒にいるよ。";
    if(/電池|バッテリ/.test(q))return "電池残量は 87% だよ。まだ余裕があるね。";
    if(/コード|アプリ|作って|zcode/i.test(q))return "まず zcode で main.js を開こう。小さな画面から作れるよ。";
    if(/git|コミット|変更/.test(q))return "zcgit で変更を確認しよう。直近のコミットは 7ff43b5 だよ。";
    if(/ありがとう|感謝/.test(q))return "どういたしまして！ また声をかけてね。";
    return "「"+Array.from(q).slice(0,12).join("")+(Array.from(q).length>12?"…":"")+"」だね。もう少し教えて！";
}
let speakingUntil=0;
$("form").onsubmit=e=>{
    e.preventDefault();
    const q=$("prompt").value.trim();if(!q||busy)return;
    history.push(q);$("prompt").value="";busy=true;unread=false;
    speakingUntil=0;sora.setExpression("think");update();tick();
    $("note").textContent="送信しました。Tab でランチャーに戻っても処理は続きます。";
    setTimeout(()=>{
        reply=respond(q);busy=false;unread=mode!=="chat";arrival=performance.now()/1000;
        speakingUntil=arrival+1.6;sora.setExpression("happy");update();
        $("note").textContent=unread?"ソラから返信が届きました。Tab で全文を確認できます。":"返信が届きました。↑ で直前の質問を呼び出せます。";
    },3600);
};
function key(k){
    if(k==="Tab")talk();
    else if(k==="Escape")home();
    else if(mode==="chat"){
        if(k==="ArrowUp"&&!$("prompt").value&&history.length)$("prompt").value=history.at(-1);
        else return false;
    }else if(mode==="home"){
        if(k==="ArrowUp")choose(selected-1);
        else if(k==="ArrowDown")choose(selected+1);
        else if(k==="Enter")launch();
        else if(k==="Home")choose(0);
        else if(k==="End")choose(apps.length-1);
        else if(/^[a-z]$/i.test(k)){
            for(let i=1;i<=apps.length;i++){
                const n=(selected+i)%apps.length;
                if(apps[n][0][0].toLowerCase()===k.toLowerCase()){choose(n);break}
            }
        }else return false;
    }else return false;
    return true;
}
window.addEventListener("keydown",e=>{
    if(e.isComposing||e.keyCode===229||e.ctrlKey||e.metaKey||e.altKey)return;
    if(e.repeat&&["Tab","Enter"].includes(e.key))return e.preventDefault();
    if(key(e.key))e.preventDefault();
});
$("prev").onclick=()=>choose(selected-1);$("next").onclick=()=>choose(selected+1);
$("open").onclick=launch;$("power").onclick=power;
$("tab").onclick=$("back").onclick=$("mini").onclick=$("bubble").onclick=$("toast").onclick=talk;
$("close").onclick=home;
document.querySelectorAll("[data-key]").forEach(b=>b.onclick=()=>{
    if(mode==="chat"&&b.dataset.key==="Enter")$("form").requestSubmit();else key(b.dataset.key);
});
const main=document.querySelector("main");
function fit(){$("lcd").style.transform="scale("+$("viewport").getBoundingClientRect().width/960+")"}
new ResizeObserver(fit).observe($("viewport"));
document.querySelectorAll("#zoom button").forEach((b,i)=>b.onclick=()=>{
    main.style.width="min("+(320*(i+1)+60)+"px,96vw)";
    document.querySelectorAll("#zoom button").forEach(x=>x.classList.toggle("active",x===b));fit();
});
choose(2);update();fit();

function tick(){
    const d=new Date(),two=n=>String(n).padStart(2,"0");
    $("date").textContent=two(d.getMonth()+1)+"/"+two(d.getDate())+"  "+["SUN","MON","TUE","WED","THU","FRI","SAT"][d.getDay()];
    const time=two(d.getHours())+":"+two(d.getMinutes()),c=$("clock").getContext("2d");
    c.clearRect(0,0,33,8);c.fillStyle="#fff";
    for(let i=0;i<5;i++)for(let y=0;y<7;y++){
        const r=parseInt(digits[time[i]===":"?10:+time[i]].slice(2*y,2*y+2),16);
        for(let x=0;x<5;x++)if(r&(16>>x))c.fillRect(i*7+x,y,1,1);
    }
    for(const [id,v] of [["cpu",(busy?57:11)+d.getSeconds()%6],["mem",running?busy?49:36:24]]){
        $(id).style.setProperty("--p",v+"%");$(id+"Val").textContent=v+"%";
    }
}
tick();setInterval(tick,1000);

// Bind both sprite sets once. The two previews share the same system canvas.
globalThis.OffscreenCanvas=Surface;
initStage();bindRig(sora,"");const full=art;bindRig(mini,"");Object.assign(art,full);
const surface=new Surface(304,154),tiny=new Surface(88,78);
const screen=$("sky").getContext("2d");screen.imageSmoothingEnabled=false;
const small=$("mini").getContext("2d");
const {sin}=Math;
configureSky({daylight:"night",visible:false});
function frame(now){
    const t=now/1000;
    if(t>speakingUntil&&speakingUntil){speakingUntil=0;if(!busy)sora.setExpression("calm")}
    if(mode!=="app"){
        const chat=mode==="chat";
        beginPose(surface,t);skyline(surface,t);
        screen.clearRect(0,0,320,170);
        if(chat){
            sora.draw(t,t<speakingUntil?2+Math.round(2*Math.abs(sin(t*14))):0,sora.blink(t));
            screen.drawImage(surface.canvas,0,0,304,144,0,0,320,144);
        }else{
            screen.save();screen.translate(320,0);screen.scale(-1,1);
            screen.fillStyle="#102171";screen.fillRect(0,0,188,22);
            screen.drawImage(surface.canvas,123,0,181,154,0,22,188,130);
            screen.restore();
            tiny.clear(0);beginPose(tiny,t);
            tiny.ctx.save();tiny.ctx.translate(-39,0);tiny.ctx.scale(1.9,1.9);
            const pose=!running?4:busy?3:t-arrival<2.5?0:2;
            chibis[pose](152,73,t-arrival);tiny.ctx.restore();small.clearRect(0,0,88,78);small.drawImage(tiny.canvas,0,0);
        }
    }
    requestAnimationFrame(next);
}
let last=-100;
function next(now){if(now-last>=40){last=now;frame(now)}else requestAnimationFrame(next)}
frame(performance.now());
