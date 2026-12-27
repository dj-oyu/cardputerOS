import {createServer} from "node:http";
import {readFileSync,existsSync} from "node:fs";
import avatar_fox from "./characters/avatar_fox.js";
import avatar_jelly from "./characters/avatar_jelly.js";
import avatar_sora from "./characters/avatar_sora.js";
import avatar_rabbit from "./characters/avatar_rabbit.js";
import avatar_denjiro from "./characters/avatar_denjiro.js";
import avatar_bon from "./characters/avatar_bon.js";
import avatar_cat from "./characters/avatar_cat.js";
import Chibi from "./characters/Chibi.js";
import {initStage,target,cache,bg} from "./shared/draw.js";
import {art,bindRig,portrait} from "./shared/motion.js";
import {configureSky,skyStatus} from "./shared/city.js";
import {createExpressionControl} from "./shared/expression.js";
const expressions=createExpressionControl();

const scenes=[avatar_fox,avatar_jelly,avatar_sora,avatar_rabbit,avatar_denjiro,avatar_bon,avatar_cat,Chibi];
const {sin,cos,round:R,abs,max,min}=Math;
const h=UI.createElement, stage=existsSync("/sd/portrait.mode");
let index=0, previous=-1, origin=0;
initStage();
let input="", message="", busy=false, talking=0, levels=[], started=0;
bindRig(scenes[index]);
// Procedural portraits such as the CRT have no sprite atlas.
function hasPortrait(scene){
    return !!art || (!scene.parts && scene.backdrop && scene.draw);
}
function animate(ctx,time){
    const scene=scenes[index];
    if(index!==previous){
        if(!hasPortrait(scene)){target(bg);scene.background()}
        previous=index;
        origin=time;
    }
    target(ctx);
    const t=(time-origin)*.001;
    const now=performance.now(), level=levels[Math.floor((now-started)/50)];
    const rest=scene.restMouth??(scene.setExpression?0:1);
    expressions.update(scene,now);
    const m=level!==undefined ? (level===0?rest:1+R(5*level)) :
        busy?rest:now<talking || (!message&&!scene.setExpression&&scene.restMouth===undefined)?2+R(2*abs(sin(t*10)+.3*cos(t*17))):rest;
    if(hasPortrait(scene))portrait(scene,ctx,t,m);
    else{ctx.drawImage(cache,0,0);scene.fallback(t,m)}
}
function select(i){
    index=(i+scenes.length)%scenes.length;
    levels=[];talking=0;
    expressions.reset(scenes[index]);
    bindRig(scenes[index]);
    message="";
    redraw();
}
const config="/sd/zclaw/config.json";
async function chat(q){
    q=q.trim().slice(0,128);
    if(!q || busy)return "";
    busy=true;message="Thinking...";redraw();
    try{
        if(existsSync(config)){
            const {url,agent,secret}=JSON.parse(readFileSync(config,"utf8"));
            if(!/^https?:\/\/[^?#]+\/webhook$/.test(url) || secret && !url.startsWith("https://"))
                throw Error("Invalid gateway");
            const headers={"Content-Type":"application/json"};
            if(secret)headers["X-Webhook-Secret"]=secret;
            const res=await fetch(url+"?agent="+encodeURIComponent(agent),{
                method:"POST",headers,body:JSON.stringify({message:q}),redirect:"error",signal:AbortSignal.timeout(30000)
            });
            if(!res.ok)throw Error("Webhook error");
            const data=await res.json();
            if(typeof data.response!=="string")throw Error("No answer");
            message=data.response.slice(0,300);
        }else{
            await new Promise(resolve=>setTimeout(resolve,350));
            message=/こんにちは|おはよう/.test(q)?"こんにちは。今日は何を作りましょうか。":
                /hello|^hi/i.test(q)?"Hi! What shall we build?":
                /時間|time/i.test(q)?new Date().toISOString().slice(11,19)+" UTC":
                /[ぁ-鿿]/.test(q)?"「"+q.slice(0,24)+"」ですね。":"You said: "+q;
        }
        return message;
    }catch{
        message="Gateway unavailable";return message;
    }finally{
        busy=false;talking=performance.now()+2300;redraw();
    }
}
// Enabled only by the private QEMU launcher. The offline SD opens no listener.
if(existsSync("/sd/avatar.key")){
    const secret=readFileSync("/sd/avatar.key","utf8");
    createServer((req,res)=>{
        if(req.method!=="POST" || req.headers["x-avatar"]!==secret){res.statusCode=403;res.end();return}
        let data="";
        req.on("data",b=>{if(data.length<4096)data+=b.toString()});
        req.on("end",async()=>{
            try{
                const p=JSON.parse(data);
                if(p.scene!==undefined && Number.isInteger(p.scene) && p.scene>=0 && p.scene<scenes.length)select(p.scene);
                configureSky(p);
                if(p.expression!==undefined)expressions.call(scenes[index],p.expression,performance.now());
                if(Array.isArray(p.levels)){
                    levels=p.levels.slice(0,500).map(v=>max(0,min(1,v/100)));
                    started=performance.now();
                    talking=0;
                }
                const reply=typeof p.text==="string"?await chat(p.text):"";
                res.end(JSON.stringify({reply,scene:scenes[index].id,name:scenes[index].name,expression:expressions.update(scenes[index],performance.now()),...skyStatus(),online:existsSync(config)}));
            }catch{res.statusCode=400;res.end()}
        });
    }).listen(8117,"0.0.0.0");
}
export default function App(){
    if(stage && hasPortrait(scenes[index]))return h(Column,{gap:1},
        h(Canvas,{width:304,height:message?134:154,fps:30,onFrame:animate}),
        message?h(Text,{color:0xd5e7ff},message):false);
    return h(Column,{gap:1},h(Canvas,{width:304,height:104,fps:30,onFrame:animate}),
        h(Text,{color:0xd5e7ff},message||scenes[index].label),
        h(Row,{gap:4},h(Button,{onPress:()=>select(index-1)},"< Prev"),
            h(Input,{placeholder:"Chat",value:input,maxLength:64,onChange:v=>{input=v;redraw()},
                onSubmit:v=>{if(!busy && v.trim()){input="";chat(v)}}}),
            h(Button,{onPress:()=>select(index+1)},"Next >")));
}
