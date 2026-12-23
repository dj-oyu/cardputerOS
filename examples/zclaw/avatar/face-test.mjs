// Run with Node. Inspect actual sprite placements before rasterization.
import {fileURLToPath} from "node:url";
import assert from "node:assert/strict";
import pilot from "./characters/B1.js";
import {art,bindRig,beginPose} from "./shared/motion.js";
const {sin,cos}=Math;
bindRig(pilot,fileURLToPath(new URL("./layers/",import.meta.url)));
const names=new Map(Object.entries(art).map(([name,buf])=>[buf,name]));
const calls=[];
const c={width:304,height:154,drawSprite(buf,...p){calls.push([names.get(buf),...p])},fillOval(){},fillRect(){}};
// Independent floating-point reference for the native 2-key rig.
const poseRig=(buffer,f)=>{
    const r=new Float32Array(buffer);
    for(let j=0;j<r.length;j+=12){
        const p=r[j]*12, a=p<0?0:Math.atan2(r[p+10],r[p+9]);
        const x=r[j+1]*(1-f)+r[j+4]*f,y=r[j+2]*(1-f)+r[j+5]*f;
        const angle=a+r[j+3]*(1-f)+r[j+6]*f;
        r[j+7]=(p<0?0:r[p+7])+x*cos(a)-y*sin(a);
        r[j+8]=(p<0?0:r[p+8])+x*sin(a)+y*cos(a);
        r[j+9]=cos(angle);r[j+10]=sin(angle);r[j+11]=j/12;
    }
};
c.poseRig=poseRig;
function run(t,m,blink){
    beginPose(c,t,pilot.yawBias);
    pilot.draw(t,m,blink);
}
let peak=0;
for(let i=0;i<1800;i++){
    calls.length=0;
    run(i/60,1+i%6,(i%8)/10);
    const [,x,y,,,a]=calls.find(p=>p[0]==="skin");
    for(const [part,u,v,w,h,b] of calls){
        if(part!=="eye" && part!=="smile")continue;
        assert.equal(a,b);
        if(part==="eye"){
            assert.equal(Math.abs(w),32);
            assert.ok(Math.abs(h-32*21/25*(1-(i%8)/10))<1e-9);
        }
        const localX=(u-x)*Math.cos(a)+(v-y)*Math.sin(a);
        const localY=(v-y)*Math.cos(a)-(u-x)*Math.sin(a);
        const dx=localX-(part==="eye"?Math.sign(w)*24:0);
        const dy=localY-(part==="eye"?8:28+h*.25);
        peak=Math.max(peak,Math.hypot(dx,dy));
    }
    assert.equal(calls.filter(p=>p[0]==="eye").length,2);
    assert.equal(calls.filter(p=>p[0]==="smile").length,1);
}
console.log("B1 maximum local anchor error (px)",peak);
assert.ok(peak<.0001);
