import {createSunset} from "./raster.js";
import {c,target,cache,bg,rect,dot,line,pill,spark,white,mixRGB,stageAtlas} from "./draw.js";
import {setupClouds,configureWeather,advanceClouds,weather,randomBelow,covered,drawBanks,opacity,refreshTape} from "./clouds.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;
let baseSize=0,clockDirty=true;
const clock=new Date();
let minute=-1;
export let period=1; // dawn, day, dusk, night (also used by Home)
let sunset=null,sunWave=0;
// avatar_sora: the sky occupies the first offscreen surface. The second holds keyed
// strips for the skyline (0..53), passing clouds (54..95) and speech (96..169).
let atlas=null, sheet=null, daylight="auto", light="", nextClock=0, clockDelta=null;
let balloon="Ready to code?",showBalloon=true,captionDirty=true;
let night=false,morning=false,evening=false,lowSun=false,sunX=0,sunY=0;
const glints=new Int16Array(40);
export function resetSky(){baseSize=0;nextClock=0}
export function configureSky(p){
    if(Number.isInteger(p.sunWave)&&p.sunWave>=0&&p.sunWave<=2){
        if(evening&&Boolean(sunWave)!==Boolean(p.sunWave))baseSize=0;
        sunWave=p.sunWave;
    }
    if(Number.isFinite(p.localMs)&&p.localMs>=0&&p.localMs<86400000){
        clockDelta=p.localMs-performance.now();nextClock=0;
    }
    if(["auto","morning","day","evening","night"].includes(p.daylight)){
        daylight=p.daylight;nextClock=0;
    }
    if(typeof p.balloon==="string"){
        balloon=p.balloon.slice(0,90);captionDirty=true;
    }
    if(typeof p.visible==="boolean")showBalloon=p.visible;
    configureWeather(p);
    updateLight();
}
export function skyStatus(){
    return {daylight,light,balloon,visible:showBalloon,weather,sunWave};
}
let secondsOfDay=0;
export function localSeconds(){
    updateLight();
    return secondsOfDay;
}
export function updateLight(){
    const now=performance.now();
    if(now<nextClock)return minute;
    refreshTape(now);
    // Oxide may run in UTC while the system clock uses a user-selected zone.
    clock.setTime(Date.now());
    const east=typeof soraOffsetMinutes==="number"?soraOffsetMinutes:-clock.getTimezoneOffset();
    clock.setTime(clock.getTime()+east*60000);
    nextClock=now+min(1000,60000-clock.getUTCSeconds()*1000-clock.getUTCMilliseconds());
    const stamp=Math.floor(clock.getTime()/60000);
    if(stamp!==minute){minute=stamp;clockDirty=true}
    secondsOfDay=clockDelta===null?
        clock.getUTCHours()*3600+clock.getUTCMinutes()*60+clock.getUTCSeconds():
        Math.floor((now+clockDelta)/1000)%86400;
    const hour=Math.floor(secondsOfDay/3600);
    const next=daylight==="auto"?(hour<5||hour>=18?"night":hour<10?"morning":hour<16?"day":"evening"):daylight;
    if(next!==light){
        light=next;baseSize=0;
        period=next==="morning"?0:next==="day"?1:next==="evening"?2:3;
    }
    return minute;
}
function citySky(height){
    night=light==="night";morning=light==="morning";evening=light==="evening";lowSun=morning||evening;
    sunX=night?150:morning?44:evening?119:136;
    sunY=R(height*(night?.24:morning?.606:evening?.67:.17));
    const top=night?0x102171:morning?0x619fd7:evening?0x365da6:0x0962b9;
    const mid=night?0x4b38c7:morning?0xb9e5fa:evening?0xffa19c:0x42b2ed;
    const edge=night?0xff83bb:morning?0xfff3da:evening?0xffecad:0xfffbd7;
    target(bg);
    for(let y=0;y<height;y++){
        const q=y/height;
        const col=q<.60?mixRGB(top,mid,q/.60):mixRGB(mid,edge,min(1,(q-.60)/.26));
        rect(0,y,304,1,col);
    }
    if(night){
        // Offset halftone screen. Density rises toward the violet horizon.
        for(let j=0;j<height*.8;j+=6){
            const r=j>height*.35?2:1;
            for(let x=3+(j%12?3:0);x<304;x+=6)
                rect(x,j,r,r,j<height*.36?0x29369a:j<height*.58?0x3231a7:0x6e41b6);
        }
    }
    const sx=sunX,sy=sunY;
    const rad=night?11:morning?15:evening?(sunWave?19:17):13;
    const glow=night?0x5754bd:morning?0xfff3cd:evening?0xffda95:0xfff8cb;
    // Narrow horizontal strokes leave a soft corona around the disk.
    for(let y=-36;y<=36;y++){
        const q=(sy+y)/height;
        if(q<0||q>.89)continue;
        const col=q<.60?mixRGB(top,mid,q/.60):mixRGB(mid,edge,min(1,(q-.60)/.26));
        for(let i=36;i>rad;i-=3){
            if(abs(y)>=i)break;
            const span=R(sqrt(i*i-y*y));
            rect(sx-span,sy+y,2*span+1,1,mixRGB(col,glow,(36-i)/(36-rad)*.8));
        }
    }
    if(evening&&sunWave){
        if(!sunset)sunset=createSunset();
        sunset.prepare(sx,sy,height);
    }else dot(sx,sy,rad,night?0xffefa5:0xfffadd);
    if(night){
        dot(sx-4,sy-4,rad-1,0x302d9c);
        for(let j=0;j<65;j++)dot((j*113+9)%304,(j*j*13+j*5+9)%R(height*.7),1,j%3?0x909cff:0xb8ceff);
    }
    clockDirty=true;
}
function two(n){return n<10?"0"+n:String(n)}
function paintClock(x=6){
    pill(x,3,116,19,3,0x68ecff);
    pill(x+1,4,114,17,2,0x071242);
    c.drawLabel(two(clock.getUTCMonth()+1)+"/"+two(clock.getUTCDate()),x+6,5,40,0x9ef9ff,1);
    rect(x+49,7,1,11,0x456aa2);
    c.drawLabel(two(clock.getUTCHours())+":"+two(clock.getUTCMinutes()),x+54,6,60,0xffffff,2);
}
export function fallbackClock(x){
    updateLight();
    paintClock(x);
}
function cityStrips(height){
    if(!atlas){atlas=stageAtlas();sheet=atlas.getContext("2d")}
    target(sheet);c.clear(0);
    const far=night?0x433fb2:morning?0x93bbd5:evening?0xca7797:0x76bbd7;
    const shadow=night?0x060b38:morning?0x365784:evening?0x3a3e73:0x16528d;
    const wall=night?0x191955:morning?0x648eb5:evening?0x99567c:0x328ac9;
    const window=night?0xffe587:morning?0xfff1c5:evening?0xffca88:0x93e1ff;
    // Three rows of roofs share a single cached silhouette.
    for(let i=0;i<44;i++){
        const h=13+(i*17%19);
        rect(i*7,54-h,9,h,far);
        rect(i*7+2,52-h,4,3,far);
    }
    for(let i=0;i<20;i++){
        const x=i*16-4,h=14+((i*13+7)%22)+(i===3||i===9?10:0),y=54-h;
        rect(x,y,15,h,shadow);rect(x+1,y,10,h,wall);
        rect(x+2,y-2,7,2,shadow);
        if(i%3===0){rect(x+5,y-7,1,6,shadow);rect(x+5,y-7,1,1,0xff6956)}
        for(let j=0;j<3;j++)for(let k=0;k<h-4;k+=5){
            const lit=(k+j*3+i*7)%11;
            if(!night||lit<6)rect(x+2+j*4,y+2+k,2,3,lit<4?window:night?0x556edd:far);
        }
        glints[i*2]=x+6;glints[i*2+1]=y+2;
    }
    for(let i=0;i<14;i++){
        const h=5+i*7%11;
        rect(i*23,54-h,19,h,shadow);
        for(let j=0;j<3;j++)rect(i*23+j*5+2,57-h,3,2,night?0x4765cc:wall);
    }
    setupClouds(atlas,light,sunX,sunY);captionDirty=true;
}
function caption(){
    target(sheet);
    rect(0,96,132,74,0);
    const lineColor=0x64f5ff,fill=0x080e42;
    // Pixel-stepped border, with a tail pointing at the pilot.
    for(let y=0;y<55;y++){
        const edge=max(0,7-min(y,54-y));
        rect(edge,96+y,124-edge*2,1,lineColor);
        if(y>=2&&y<=52)rect(edge+2,96+y,120-edge*2,1,fill);
    }
    for(let j=0;j<9;j++){
        rect(94+j*2,149+j,17-j,1,lineColor);
        if(j<7)rect(97+j*2,148+j,11-j,1,fill);
    }
    for(let j=0;j<3;j++)rect((morning?64:51)+10*j,159,5,5,lineColor);
    const words=balloon.trim().split(/\s+/),lines=[];
    let line="",units=0;
    for(const word of words){
        const width=[...word].reduce((n,ch)=>n+(ch.charCodeAt(0)>127?2:1),0);
        if(line&&units+1+width>12){lines.push(line);line="";units=0}
        if(line){line+=" ";units++}
        for(const ch of word){
            const n=ch.charCodeAt(0)>127?2:1;
            if(units+n>12){lines.push(line);line="";units=0}
            line+=ch;units+=n;
        }
    }
    if(line)lines.push(line);
    const rows=min(3,lines.length);
    for(let i=0;i<rows;i++){
        let str=lines[i];
        if(i===2&&lines.length>3)str=[...str].slice(0,4).join("")+"...";
        const wide=/[^\x20-\x7e]/.test(str);
        const zoom=!wide&&str.length<=9?2:1;
        const width=zoom===2?str.length*12:[...str].reduce((n,ch)=>n+(ch.charCodeAt(0)>127?12:8),0);
        c.drawLabel(str,max(6,R((124-width)/2)),96+R((55-rows*16)/2)+i*16,112,0xf6fbff,zoom);
    }
    // Spare atlas strips for warm horizontal and vertical bloom.
    if(morning){
        for(let j=0;j<5;j++){
            const edge=abs(j-2);
            rect(edge*3,165+j,33-edge*6,1,0xffdc99);
            rect(48+edge,165+j,19-edge*2,1,0xfffbe1);
        }
        rect(132,96,4,22,0xffedbb);
    }
    captionDirty=false;
}
const sunlight=new Float32Array(20);
const flashStart=new Float32Array(20),flashEnd=new Float32Array(20);
let solar=1;
function castLight(height){
    const sy=sunY;
    let hits=0;
    for(let y=-8;y<=8;y+=4)for(let x=-8;x<=8;x+=4)
        hits+=covered(sunX+x,sy+y);
    solar=1-hits/25;
    if(morning)return;
    for(let i=0;i<20;i++){
        const dx=glints[i*2]-sunX,dy=height-54+glints[i*2+1]-sy;
        let shadow=0;
        for(let j=4;j<=24;j+=4){
            const x=R(sunX+dx*j/dy);
            shadow+=covered(x,sy+j)*2+covered(x-3,sy+j)+covered(x+3,sy+j);
        }
        const prev=sunlight[i];
        sunlight[i]=solar*(1-min(1,shadow/14));
        if(sunlight[i]>.51&&prev<=.51)flashEnd[i]=0;
    }
}
function reflections(t,height){
    for(let i=0;i<20;i++){
        const f=sunlight[i];
        if(f<.34)continue;
        if(t>=flashEnd[i]){
            flashStart[i]=t+randomBelow(240)*.01;
            flashEnd[i]=flashStart[i]+.24+randomBelow(32)*.01;
        }
        if(t<flashStart[i])continue;
        const k=f*sin(PI*(t-flashStart[i])/(flashEnd[i]-flashStart[i]));
        if(k<.18)continue;
        const x=glints[i*2],y=height-54+glints[i*2+1];
        rect(x,y,2,3,mixRGB(0x96dafa,0xffffce,k));
        if(k>.48)spark(x,y+1,R(4*k),k>.78?0xfffef0:0xc2faff);
    }
}
function dawnBloom(ctx,height){
    // The light reaching the roofs follows the same disk samples as the rays.
    if(solar<.04)return;
    for(let i=1;i<=7;i++){
        const x=glints[i*2]-6,y=height-56+glints[i*2+1];
        const f=solar*max(0,1-abs(x+7-sunX)/62);
        if(f<.08)continue;
        const edge=x+7<sunX?x+14:x;
        ctx.drawKeyed(atlas,x-9,y-6,0,165,33,5,40*f);
        ctx.drawKeyed(atlas,x-9,y-3,0,165,33,5,78*f);
        ctx.drawKeyed(atlas,x-9,y,0,165,33,5,64*f);
        ctx.drawKeyed(atlas,x-2,y-2,48,165,19,5,123*f);
        ctx.drawKeyed(atlas,x,y,50,167,15,1,255*f);
        ctx.drawKeyed(atlas,x+2,y-2,50,167,7,1,200*f);
        ctx.drawKeyed(atlas,edge-1,y,132,96,3,11,88*f);
        ctx.drawKeyed(atlas,edge,y,132,96,1,7,222*f);
    }
}
export function skyline(ctx,t){
    updateLight();
    const height=ctx.height;
    if(baseSize!==height){
        citySky(height);cityStrips(height);baseSize=height;
    }
    const changed=advanceClouds(height,t);
    if(changed===2)flashEnd.fill(0);
    if(captionDirty)caption();
    if(clockDirty){target(bg);paintClock();clockDirty=false}
    target(ctx);ctx.drawImage(cache,0,0,0,0,304,height);
    if(evening&&sunWave)sunset.draw(sunX,sunY,t,sunWave===1?2.65:4.6);
    if(night){
        for(let j=0;j<10;j++){
            const u=(j*71+60)%300,v=7+j*37%R(height*.48),k=sin(t*2+j*5);
            if(k>.58)spark(u,v,k>.90?2:1,k>.87?white:0x92b4ed);
        }
        const y=R(height*.24);
        spark(155,y+6,2+R(sin(t*2)),0xfffadb);
    }
    if(changed&&(morning||(!night&&!lowSun)))castLight(height);
    if(!night&&!lowSun){
        const sy=sunY;
        for(let i=0;i<20;i+=3){
            const u=glints[i*2],strength=sunlight[i];
            if(strength>.12)ctx.fillTriangle(sunX,sy,u-10,height-14,u+9,height-14,
                0xfff4b8,65*strength);
        }
    }
    if(opacity)drawBanks(ctx,opacity);
    if(lowSun){
        for(let j=0;j<6;j++){
            const x=R((t*21+62+j*11)%350)-24,y=R(height*.115+sin(t*1.4+j*.3)*4+abs(j-3)*4);
            const v=R(2*sin(t*7+j));
            line(x-3,y+v,x,y+1,0x21264c);line(x,y+1,x+3,y+v,0x21264c);
        }
    }
    ctx.drawKeyed(atlas,0,height-54,0,0,304,54);
    if(morning)dawnBloom(ctx,height);
    if(!night&&!lowSun)reflections(t,height);
    else for(let j=0;j<3;j++){
        const p=t*(night?.78:1.3)+j*6.3, i=(Math.floor(p)*7%20)*2;
        const k=sin(PI*(p%1)),x=glints[i],y=height-54+glints[i+1];
        if(night)rect(x,y,2,3,k>.55?white:0xd58664);
        else if(k>.4)spark(x,y+2,R(k*(lowSun?2:4)),k>.85?0xfffcdb:0xaeedff);
    }
    if(showBalloon&&balloon)ctx.drawKeyed(atlas,6,min(lowSun?24:35,height-70),0,96,126,69);
    // Restore the clock over clouds and birds without a third canvas.
    ctx.drawImage(cache,6,3,6,3,116,19);
}
