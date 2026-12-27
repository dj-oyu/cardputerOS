import {c,rect,pill} from "./draw.js";
import {refreshTape} from "./clouds.js";

const {min}=Math;
const clock=new Date();
let minute=-1,nextClock=0,clockDelta=null;
export let daylight="auto",light="",period=1;
export function resetClock(){nextClock=0}
export function configureClock(p){
    if(Number.isFinite(p.localMs)&&p.localMs>=0&&p.localMs<86400000){
        clockDelta=p.localMs-performance.now();nextClock=0;
    }
    if(["auto","morning","day","evening","night"].includes(p.daylight)){
        daylight=p.daylight;nextClock=0;
    }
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
    const east=typeof zclawOffsetMinutes==="number"?zclawOffsetMinutes:-clock.getTimezoneOffset();
    clock.setTime(clock.getTime()+east*60000);
    nextClock=now+min(1000,60000-clock.getUTCSeconds()*1000-clock.getUTCMilliseconds());
    const stamp=Math.floor(clock.getTime()/60000);
    minute=stamp;
    secondsOfDay=clockDelta===null?
        clock.getUTCHours()*3600+clock.getUTCMinutes()*60+clock.getUTCSeconds():
        Math.floor((now+clockDelta)/1000)%86400;
    const hour=Math.floor(secondsOfDay/3600);
    const next=daylight==="auto"?(hour<5||hour>=18?"night":hour<10?"morning":hour<16?"day":"evening"):daylight;
    if(next!==light){
        light=next;
        period=next==="morning"?0:next==="day"?1:next==="evening"?2:3;
    }
    return minute;
}
function two(n){return n<10?"0"+n:String(n)}
export function paintClock(x=6){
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
