import {period} from "../shared/city.js";
import {randomBelow} from "../shared/clouds.js";
import {W,c,cache,bg,mixRGB,rect,dot,oval,spark,ink,white,poly,badge,stageAtlas} from "../shared/draw.js";
import {art,scale,offset,createRig,createFlow,createSkinGrid,ellipse,faceFrame,faceOval,faceShape,faceStroke,mouth} from "../shared/motion.js";
import {field,cells} from "../shared/fire-field.js";
const {sin,cos,round:R,abs,max}=Math;

function pine(x,y,s,col){
    rect(x-1,y-s,3,s,col);
    for(let j=0;j<3;j++)for(let i=0;i<s*.48;i++)
        rect(x-R(i*.48),y-s+j*s*.21+i,2*R(i*.48)+1,1,col);
}
function camp(){
    const sky=0x111437;
    c.clear(sky);badge("C4",0xb9a8ff);
    for(let i=0;i<27;i++)rect(i*61%300,i*37%43,1,1,white);
    for(let x=0;x<W;x++){
        const y=R(32+14*abs(sin(x*.038))+3*sin(x*.2));
        rect(x,y,1,60,0x726ab4);rect(x,y+3+3*sin(x*.13),1,55,0x32367a);
    }
    for(let j=0;j<25;j++)pine(j*13,88,26+j*17%33,0x131a44);
    dot(242,17,12,0xffe899);dot(237,13,11,sky);
    rect(0,81,304,23,0x194146);
    for(let j=0;j<9;j++)pine(j*43,85,40+j*17%26,0x0b1930);
    rect(39,44,9,21,0x733c49);rect(36,42,15,4,0x241831);
    rect(31,61,70,27,0x8d4b47);
    for(let i=0;i<5;i++)rect(31,63+i*5,70,1,0x442039);
    poly(23,37,0x101334,[0,29,32,1,60,1,87,29]);
    poly(29,41,0x663451,[0,22,27,0,53,0,75,22]);
    poly(32,43,0x974c40,[0,22,24,1,47,22]);
    for(let i=0;i<3;i++){
        rect(38+i*22,66,15,17,0x3a233a);
        for(let j=0;j<4;j++)rect(40+i*22+(j%2)*6,68+(j>>1)*7,5,6,0xffc752);
    }
    pine(9,97,75,0x092234);pine(288,96,77,0x0b283a);pine(261,95,54,0x0b283a);
    for(let i=0;i<5;i++)oval(177,94,69-i*10,11-i,0x254445+i*0x101003);
    for(let i=0;i<9;i++)dot(177+34*cos(i*.7),92+6*sin(i*.7),6,0x443953);
}
function fire(t,m){
    for(let i=0;i<8;i++){
        const a=(t*.7+i*.125)%1;
        dot(43+19*a+3*sin(t+a*9),40-38*a,2+3*a,0x544a77);
        dot(176+15*sin(i*4+a*3),58-40*a,1,0xffbc53);
    }
    spark(124,16,3+R(1.5*sin(4*t)),white);spark(219,29,2+R(sin(4*t)),white);
    const x=177+sin(4*t)*2,y=74+2*cos(5*t);
    for(let i=-1;i<=1;i++){
        const u=x+i*14;
        dot(u,y,12,0xff5b21);
        poly(u,y,0xff5b21,[-12,0,3+R(4*sin(t*6+i)),-34+12*abs(i)+R(5*cos(t*6+i)),12,0]);
    }
    dot(x,y,22,0xff952b);dot(x,y+4,17,0xffe95a);
    poly(x,y,0xffe95a,[-16,5,4+R(6*sin(t*6)),-21,14,6]);
    for(let s of [-1,1])oval(x+s*8,y+2,2,t%2.5<.15?1:4,ink);
    oval(x,y+7,3,m,0x741e2c);
    for(let i=0;i<4;i++){dot(148+i*19,98,8,0x302943);oval(148+i*19,95,7,4,0x8278a5)}
}

let expression="calm",cachedHeight=0,cachedLight=-1;
const skyTop=[0x7ab5e6,0x307dd3,0x803b82,0x080e36];
const skyEdge=[0xf7e8cf,0xb5eaf9,0xff9c61,0x393477];
const sunY=[21,12,29],wash=[0xb7e7ff,0x76cbed,0xf97747],strength=[65,46,48];
const embers=new Uint8Array(18);
function campSky(dst){
    for(let y=0;y<64;y++)
        dst.fillRect(0,y,W,1,mixRGB(skyTop[period],skyEdge[period],y/63));
    if(period===3){
        for(let i=0;i<24;i++){
            const x=(i*83+embers[i%18])%W,y=3+(i*19+embers[(i+3)%18])%38;
            dst.fillRect(x,y,1,1,0xfff7dd);
            if(i%7===0){
                dst.fillRect(x-2,y,5,1,0xbadfff);
                dst.fillRect(x,y-2,1,5,white);
            }
        }
        for(let y=-11;y<=11;y++){
            const r=R(Math.sqrt(121-y*y)),cut=121-(y+3)*(y+3);
            const left=cut<0?-r:max(-r,R(Math.sqrt(cut))-6);
            if(left<=r)dst.fillRect(246+left,16+y,r-left+1,1,0xffee9e);
        }
    }else dst.fillCircle(245,sunY[period],period===2?11:7,period===2?0xffdb88:0xfff9cd);
    if(period===0){
        for(let i=0;i<3;i++){
            const x=134+i*14,y=10+(embers[i]%9);
            dst.drawLine(x-3,y-2,x,y,0x445474);dst.drawLine(x,y,x+3,y-2,0x445474);
        }
    }
}
function campScene(dst,shift,height){
    const chat=height===108;
    const ground=chat?74:max(64,R(height*.45)),bottom=chat?117:height;
    dst.clear(skyEdge[period]);
    campSky(dst);
    dst.drawSprite(art.campRidge,152,ground-23.5,304,59);
    dst.drawSprite(art.campPines,152+shift,ground-12,308,44);
    dst.drawSprite(art.campGround,152,(ground+bottom)*.5,304,bottom-ground);
    dst.drawSprite(art.campCabin,59,ground-18.5,81,57);
    dst.drawSprite(art.campLogs,254,ground+5.5,48,27);
    dst.drawSprite(art.campFir,10,ground-21.5,52,69);
    dst.drawSprite(art.campFir,297,ground-23.5,-52,69);
    if(period!==3){
        const tint=wash[period],alpha=strength[period];
        dst.fillTriangle(0,0,W,0,W,height,tint,alpha);
        dst.fillTriangle(0,0,W,height,0,height,tint,alpha);
    }
}
const root=createRig(4),wind=createFlow(),fireSkin=createSkinGrid("thermal",8,10);
function startFire(temp,noise,tick){
    const {Worker,copy,now}=globalThis.__czWorkers;
    const frames=new SharedArrayBuffer(32+3*cells),state=new Int32Array(frames,0,8);
    const tape=new SharedArrayBuffer(256);
    copy(noise.buffer,0,tape,0,256);
    copy(temp.buffer,0,frames,32,cells);
    const fps=globalThis.soraFps||15,epoch=now()-(fps===30?22:30);
    const worker=new Worker("/sd/zclaw/shared/fire-worker.js",{workerData:{frames,noise:tape,tick,fps,epoch}});
    let shown=0,failed=false;
    worker.on("error",()=>{failed=true});
    worker.on("exit",()=>{failed=true});
    return fuel=>{
        if(failed)return -1;
        Atomics.store(state,7,fuel);
        const gen=Atomics.load(state,0),k=gen%3;
        if(gen>shown&&Atomics.compareExchange(state,1+k,0,1)===0){
            if(Atomics.load(state,4+k)===gen){
                copy(frames,32+k*cells,temp.buffer,0,cells);
                shown=gen;
            }
            Atomics.store(state,1+k,0);
        }
        if(shown)soraWorkerFrame(shown,R(1000*(now()-epoch-(shown-1)*1000/fps)));
        return shown;
    };
}
function prepareFire(set){
    const tex=set.thermal=new ArrayBuffer(4+cells*4);
    new Uint16Array(tex,0,2).set([32,40]);
    const pixels=new Uint32Array(tex,4),temp=new Uint8Array(cells),noise=new Int8Array(256);
    wind(0);
    for(let i=0;i<256;i++)noise[i]=R(wind.tape[i]*15);
    const sim=field(noise,temp);
    let last=-1,frames=0,poll=null;
    set.flow=(t,fuel)=>{
        const tick=Math.floor(t*30);
        if(last<0||tick<last)last=tick-1;
        if(c.height===108&&typeof soraWorkerFrame==="function"){
            // The shared mesh benchmark caches immutable textures. Our
            // palette output changes every tick, even during warm-up.
            if(++frames===1)soraWorkerFrame(0,0);
            if(frames===32){
                try{poll=startFire(temp,noise,last)}
                catch{poll=null} // Continue the same field locally.
            }
        }
        const gen=poll?poll(fuel):0;
        if(gen<0)poll=null;
        if(gen<=0)for(let n=max(last+1,tick-2);n<=tick;n++)sim.step(n,fuel);
        last=tick;
        sim.shade(pixels);
    };
}
function flameKey(k,t){
    const lean=expression==="curious"||expression==="wink"?.17:
        expression==="puzzled"?-.16:expression==="think"?.09*sin(t*2.5):0;
    root.key(k,0,-1,158,102,lean+.055*wind(t*1.7));
    // Local offsets of the left, centre and right tongues.
    for(let i=0;i<3;i++){
        const gust=wind(t*2.1-.18*i,1),flicker=wind(t*3.8+i*.23,2+i);
        root.key(k,i+1,0,6*gust+2*flicker,(i===1?10:14)*flicker+3*gust);
    }
}
function tongues(r,t,power){
    const ca=r[9],sa=r[10];
    for(let j=0;j<=10;j++){
        const y=8*j-76,rise=max(0,(-y-20)/56);
        const wave=(wind(t*3.7+j*.21,5)*(3+2*power)+5*breeze*rise)*rise;
        // Stretch above the eyes. Limit the reach near the top of the LCD.
        const lift=power*Math.min(23,max(0,-y-21)*.86);
        const widen=1+power*.27*Math.min(1,rise*3);
        for(let i=0;i<=8;i++){
            const x=8*(i-4),f=Math.min(1,abs(i-4)/2.5);
            const p=i<4?19:43;
            const dx=r[31]-r[7]+(r[p]-r[31])*f;
            const dy=r[32]-r[8]+(r[p+1]-r[32])*f;
            const weight=rise*(.65+.35*rise);
            fireSkin.point(i,j,x*widen+wave+weight*(dx*ca+dy*sa),
                y-lift+rise*(dy*ca-dx*sa)*(1-.47*power));
        }
    }
    fireSkin.draw();
}

let soft,layer,breeze=0;
const grass=new Uint16Array(18*3);
const tuft=new Uint32Array(1+16*14),blades=new Int16Array(5*4);
const closeTuft=new Uint32Array(1+20*18);
const shadeColor=[0x10283e,0x092538,0x28162e,0x050c20];
const rimColor=[0xcceca0,0xc6e867,0xffb958,0x54918d];
const leafColors=[
    [0x173e4e,0x30716b,0x5ba878,0xb6dc87],
    [0x143d48,0x266254,0x57974f,0xabce62],
    [0x412942,0x774842,0xac713a,0xeaba52],
    [0x0c1a34,0x162e43,0x245058,0x417774]
];
function growTuft(){
    tuft[0]=16|(14<<16);
    const colors=leafColors[period];
    // Three curved, folded leaves, shaded on the side facing away from the sky.
    for(let y=0;y<14;y++)for(let x=0;x<16;x++){
        let pixel=0;
        for(let s=-1;s<=1;s++){
            const u=(14-y)/(s<0?10:s>0?8:14);
            if(u>1)continue;
            const center=7.5+s*(1.6+5.5*u*u)+(s===0?1.4*u:0);
            const d=x-center;
            if(abs(d)>.55+1.85*(1-u*u))continue;
            const shade=(u>.74?2:u>.29?1:0)+(d<0?1:0);
            pixel=0xff000000|colors[shade];
        }
        tuft[1+y*16+x]=pixel;
    }
    // The nearest blades stay outside the focus range. Soften premultiplied
    // colour and coverage together, including the transparent fringe.
    closeTuft[0]=20|(18<<16);
    for(let y=0;y<18;y++)for(let x=0;x<20;x++){
        let a=0,r=0,g=0,b=0;
        for(let j=max(0,y-4);j<=Math.min(y,13);j++){
            for(let i=max(0,x-4);i<=Math.min(x,15);i++){
                const pixel=tuft[1+j*16+i];
                const weight=(3-abs(x-i-2))*(3-abs(y-j-2));
                a+=(pixel>>>24)*weight;r+=((pixel>>16)&255)*weight;
                g+=((pixel>>8)&255)*weight;b+=(pixel&255)*weight;
            }
        }
        // Bake a broad backlit silhouette into the defocused sprite. The
        // shadow joins the leaves near the root and moves with the mesh.
        const u=(x-9.5)/9.5,v=(y-13)/6.5;
        const shadow=max(0,1-u*u-v*v);
        const coverage=a/(81*255);
        const density=1-(1-coverage)*(1-.62*coverage)*(1-.76*shadow*shadow);
        const rim=max(0,1-abs(y-3)/4);
        const light=mixRGB(shadeColor[period],rimColor[period],.65*rim*rim);
        const detail=.18;
        const tint=density-detail*coverage;
        const red=R(detail*r/81+tint*(light>>16));
        const green=R(detail*g/81+tint*((light>>8)&255));
        const blue=R(detail*b/81+tint*(light&255));
        closeTuft[1+y*20+x]=(R(255*density)<<24)|(red<<16)|(green<<8)|blue;
    }
}
function prepareLandscape(){
    soft=stageAtlas();
    layer=soft.getContext("2d");
    for(let i=0;i<embers.length;i++)embers[i]=randomBelow(96);
    campScene(bg,0,108);
    // Keep both wind directions below the 108 visible rows. Only the
    // conifers change position, so the mountain visible between them stays put.
    for(let side=0;side<2;side++){
        campScene(layer,side?2:-2,108);
        bg.drawImage(soft,152*side,110,104,40,152,30);
    }
    // Cache the defocused painting only when the lighting changes.
    layer.drawImage(cache,0,0,0,0,W,108);
    let count=1;
    for(let y=-2;y<=2;y++)for(let x=-2;x<=2;x++){
        if(x*x+y*y>5||(!x&&!y))continue;
        layer.drawKeyed(cache,x,y,0,0,W,108,R(255/++count));
    }
    growTuft();
    for(let i=0;i<grass.length;i+=3){
        const x=4+4*i+randomBelow(11);
        grass[i]=x<120?x:x+75;
        grass[i+1]=91+randomBelow(17);
        grass[i+2]=randomBelow(5);
    }
}
function landscape(ctx,t,focus){
    ctx.drawImage(cache,0,0,0,0,W,108);
    // Three broad scanline bands, confined to the conifers. Fade in a
    // two-pixel shift so the crowns sway smoothly even at low speed.
    const sway=.65*wind(t*1.12,14)+.35*wind(t*1.8-2.8,20);
    const sx=sway>0?152:0;
    for(let i=0;i<3;i++){
        const weight=abs(sway)*(1-i*.34);
        ctx.drawKeyed(cache,104,40+10*i,sx,110+10*i,152,10,R(weight*255));
    }
    const blur=R(173*(1-focus));
    if(blur)ctx.drawKeyed(soft,0,0,0,0,W,70,blur);
    for(let i=0;i<4;i++){
        const y=70+i*5;
        ctx.drawKeyed(soft,0,y,0,y,W,5,R(blur*(4-i)*.2+focus*(i+1)*23));
    }
    if(focus>0)ctx.drawKeyed(soft,0,90,0,90,W,18,R(focus*115));
}
function meadow(ctx,t){
    // Draw the twelve rooted tufts first, then the three at each lens edge.
    for(let n=0;n<18;n++){
        const close=n>=12,right=n>=15;
        const i=close?(right?51-3*(n-15):3*(n-12)):9+n*3;
        const x=grass[i],y=grass[i+1];
        const cx=16*(close?(right?W-1:1)+(right?-1:1)*(n%3)*10.5:x);
        const cy=16*(close?117:y);
        const h=close?31-3*(n%3)+grass[i+2]*.75:7+(y-91)*.35+grass[i+2];
        const w=h*(close?.66:.64);
        const phase=t*1.8-x*.016;
        const base=.35*breeze+.32*wind(phase,20);
        const tip=.35*breeze+.32*wind(phase-.32,20)+.13*wind(phase*2+i,21);
        for(let j=0;j<=4;j++){
            const z=1-j*.25,lean=(base+(tip-base)*z)*(close?.55:1);
            const mid=cx+16*h*z*z*lean,top=cy-16*h*z*(1-.38*lean*lean*z);
            blades[4*j]=R(mid-16*w);blades[4*j+2]=R(mid+16*w);
            blades[4*j+1]=blades[4*j+3]=R(top);
        }
        ctx.drawSpriteMesh(close?closeTuft.buffer:tuft.buffer,blades.buffer,1,4,!!(i&1));
    }
}
function camera(ctx,t){
    breeze=.4+.82*wind(t*.52,12)+.28*wind(t*1.4,13);
    const phase=t*.82+.52*wind(t*.35,18);
    const far=max(0,1-abs(phase%6.28-2.1)*1.12);
    landscape(ctx,t,far*far*(3-2*far));
    // Gusts travel through the grass and carry leaves across the clearing.
    for(let i=0;i<6;i++){
        const a=t*(11+embers[i]*.1)+embers[i+6]*4;
        const x=R((a+12*wind(t*.52,12))%340)-16;
        const y=R(38+embers[i+12]*.53+8*sin(a*.062+i)+6*wind(t*.8,i));
        ctx.drawLine(x,y,x+R(3*sin(a*.22)),y+1,period===3?0x597069:0xe5be62);
    }
    meadow(ctx,t);
}

function backdrop(ctx,t){
    if(cachedHeight!==ctx.height||cachedLight!==period){
        cachedLight=period;
        cachedHeight=ctx.height;
        const height=ctx.height;
        if(height===108)prepareLandscape();
        else{
            campScene(bg,0,height);
        }
    }
    if(ctx.height===108){camera(ctx,t);return}
    breeze=0;
    ctx.drawImage(cache,0,0,0,0,W,ctx.height);
}

// Local coordinates keep eyes and mouth attached to the ember, below the flow.
const puzzledMouth=[-1,2,-1,0,-.45,-1,.45,-1,1,0,1,2];
function emberFace(e,m,blink,power){
    const ink=0x361220,grin=e==="happy"||e==="laugh",thinking=e==="think";
    for(let s=-1;s<=1;s+=2){
        const u=8*s;
        if(grin||e==="wink"&&s<0){
            faceStroke(u-3,-18,u,e==="laugh"?-26:-24,u+3,-18,2,ink);
        }else{
            const half=e==="puzzled"||e==="deadpan"||e==="smug";
            const r=e==="shock"?4:half?1.3:thinking||e==="focus"?2:3;
            faceOval(u+(thinking?1.5:0),thinking?-20:-19,e==="shock"?2.5:half?2.3:e==="focus"?2:1.7,
                max(.7,r*(1-blink)),ink);
            if(e==="puzzled")faceStroke(u-3,-20,u,-19,u+3,-20,1.5,ink);
            if(e==="curious"||e==="shock"){
                const rise=e==="shock"?-29:s>0?-30:-26;
                faceStroke(u-3,-24,u,rise,u+3,-24,1.5,ink);
            }else if(thinking){
                faceStroke(u-3*s,s>0?-22:-26,u,-25,u+3*s,-25,1.5,ink);
            }else if(e==="smug"){
                faceStroke(u-3*s,-22,u,s>0?-28:-23,u+3*s,-25,1.5,ink);
            }else if(e==="focus"||e==="worry"||e==="puzzled"||power>.5){
                const slope=e==="worry"?-2:e==="puzzled"?-1:e==="focus"?3:2;
                faceStroke(u-3*s,-24+slope,u,-24,u+3*s,-24-slope,1.5,ink);
            }
        }
        if(grin||e==="wink")faceOval(12*s,-15,2,1,0xff8042);
    }
    if(e==="puzzled")faceShape(puzzledMouth,0,-14,3,m?2:1.5,ink);
    else if(e==="shock")mouth(0,-13,3,5,ink);
    else if(e==="laugh")mouth(0,-13,5,4,ink);
    else if(m)mouth(0,-13,e==="happy"?4:3,m,ink);
    else if(e==="worry")faceStroke(-3,-12,0,-16,3,-12,1.8,ink);
    else if(e==="smug")faceStroke(-4,-13,1,-10,4,-16,2,ink);
    else if(e==="think")faceStroke(-3,-12,-1,-15,2,-14,1.8,ink);
    else if(e==="deadpan")faceStroke(-4,-13,0,-13,4,-13,1.6,ink);
    else if(e==="focus")faceStroke(-3,-12,0,-14,3,-12,1.8,ink);
    else if(e==="happy"||e==="wink")faceStroke(-4,-15,0,-10,4,-15,2,ink);
    else mouth(0,-13,e==="curious"?2:3,0,ink);
}
let effort=0,previous=0;
function fireParts(t,m,blink){
    const chat=c.height===108;
    const editing=chat&&globalThis.soraMotion&&globalThis.soraEditing?.();
    const dt=Math.min(.1,max(0,t-previous));
    previous=t;
    effort=editing?Math.min(1,effort+dt*3.5):max(0,effort-dt*1.5);
    const power=effort*effort*(3-2*effort);
    const size=chat?142/154:scale;
    const e=expression,happy=e==="happy"||e==="laugh",worry=e==="worry"||e==="puzzled";
    const shock=e==="shock",thinking=e==="think";
    const pose=root.pose(t,flameKey);
    const x=chat?(pose[7]-offset)/scale:pose[7],y=pose[8]*size/scale;
    const flameScale=size/scale,heat=happy||shock?1.08:worry?.94:1;
    const glow=wind(t*3.4,6);
    faceFrame(x,y,Math.atan2(pose[10],pose[9]),flameScale*(1-.055*glow),
        flameScale*(heat+.05*glow));
    art.flow(t,R(power*24));
    tongues(pose,t,power);
    emberFace(e,m,blink,power);
    // Each ember follows a stable path. Quiet the hearth while pondering.
    for(let i=0;i<(power>.5?6:thinking?2:6);i++){
        const p=(embers[i]/96+t*(.26+embers[i+6]/300))%1;
        const drift=(embers[i+12]-48)*.3;
        ellipse(x+flameScale*(drift+3*sin(t*2+i*4)+p*(6+13*breeze)),
            y-flameScale*(42+18*power+p*(20+embers[i]/5)),1,1,p<.55?0xffed64:0xff7421);
    }
    if(chat&&period===3){
        const glint=glow+.45*wind(t*4,2);
        rect(144,98,5,1,glint>0?0xffb453:0xce7a36);
        rect(170,97,4,1,glint>.55?0xffcd75:0xd98848);
    }
}

export default {
    id:"C4",name:"焚き火",asset:"campRidge",homeX:192,restMouth:0,
    label:"Waiting for input",background:camp,fallback:fire,
    parts:["campRidge","campPines","campGround","campCabin","campLogs","campFir"],prepare:prepareFire,backdrop,draw:fireParts,
    reset(){cachedHeight=0;expression="calm";effort=previous=0},
    setExpression(key){expression=key}
};
