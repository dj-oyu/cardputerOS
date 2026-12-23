// Run with Node. Inspect actual sprite placements before rasterization.
import {fileURLToPath} from "node:url";
import {readFileSync} from "node:fs";
import assert from "node:assert/strict";
import pilot from "./characters/B1.js";
import fox from "./characters/A2.js";
import {createPortrait} from "./shared/portrait.js";
import {art,bindRig,beginPose} from "./shared/motion.js";
const {sin,cos}=Math;
bindRig(pilot,fileURLToPath(new URL("./layers/",import.meta.url)));
// Root blending must not erase the outline at any free tip.
for(const [key,row] of [["lock",27],["temple",49],["bangs",53]]){
    const src=readFileSync(new URL("./layers/"+key+".spr",import.meta.url));
    const dst=Buffer.from(art[key]),start=4+row*src.readUInt16LE(0)*4;
    assert.ok(src.subarray(start).equals(dst.subarray(start)),key);
    assert.ok(!src.equals(dst),key);
    if(key!=="lock")for(let p=7;p<src.length;p+=4)assert.equal(src[p],dst[p]);
}
const names=new Map(Object.entries(art).map(([name,buf])=>[buf,name]));
const calls=[];
let bones;
const grids=new Map();
const curves=[];
const c={width:304,height:154,drawSprite(buf,...p){calls.push([names.get(buf),...p])},fillOval(){},fillRect(){}};
// Independent floating-point reference for the native 2-key rig.
const poseRig=(buffer,f)=>{
    const r=bones=new Float32Array(buffer);
    // Both accessories attach to the head directly, never to one another.
    if(r.length===15*12){
        for(const id of [3,4,5,6,14])assert.equal(r[id*12],0);
        assert.equal(r[13*12],7);
    }
    for(let j=0;j<r.length;j+=12){
        const p=r[j]*12, a=p<0?0:Math.atan2(r[p+10],r[p+9]);
        const x=r[j+1]*(1-f)+r[j+4]*f,y=r[j+2]*(1-f)+r[j+5]*f;
        const angle=a+r[j+3]*(1-f)+r[j+6]*f;
        r[j+7]=(p<0?0:r[p+7])+x*cos(a)-y*sin(a);
        r[j+8]=(p<0?0:r[p+8])+x*sin(a)+y*cos(a);
        r[j+9]=cos(angle);r[j+10]=sin(angle);r[j+11]=j/12;
    }
};
c.drawSpriteMesh=(buf,xy,cols,rows,mirror)=>{
    const name=names.get(buf)+(mirror?"-left":"");
    if(grids.has(name))assert.equal(grids.get(name),xy);
    grids.set(name,xy);
    assert.equal(rows,name==="fox"?4:name.startsWith("eye")||name==="skin"?6:1);
    const g=new Int16Array(xy).slice(),stride=2*(cols+1);
    for(let r=0;r<rows;r++)for(let i=0;i<cols;i++){
        for(let k=0;k<2;k++){
            const a=(r+k)*stride+(i+k)*2,b=a+(1-2*k)*2,c=a+(1-2*k)*stride;
            assert.ok((g[b]-g[a])*(g[c+1]-g[a+1])>(g[c]-g[a])*(g[b+1]-g[a+1]),name);
        }
    }
    calls.push([name,g,cols,rows]);
};
c.poseRig=poseRig;
c.strokeQuad=(...args)=>curves.push(args);
function run(t,m,blink){
    beginPose(c,t);
    pilot.draw(t,m,blink);
}
let peak=0;
for(let i=0;i<1800;i++){
    calls.length=0;
    curves.length=0;
    run(i/60,1+i%6,(i%8)/10);
    assert.equal(curves.length,8);
    assert.deepEqual(curves[0].slice(0,6),curves[1].slice(0,6));
    for(const k of [2,5]){
        const [edge,start,end]=curves.slice(k,k+3);
        assert.ok(edge.every(Number.isFinite));
        assert.deepEqual(edge.slice(0,2),start.slice(0,2));
        assert.deepEqual(start.slice(4,6),end.slice(0,2));
        assert.deepEqual(edge.slice(4,6),end.slice(4,6));
    }
    const t=i/60,turn=.445*sin(t*1.48),pitch=.165*cos(t*2.13);
    const a=.22*sin(1.48*t-.3);
    const hubX=218+3*sin(t*1.48),hubY=73+1.6*sin(t*2.55);
    const sn=sin(pitch),cn=cos(pitch),sy=sin(turn),cy=cos(turn);
    const fringeAngle=Math.atan2(bones[13*12+10],bones[13*12+9]);
    for(const [,,,w,h,b] of calls.filter(p=>p[0]==="lock")){
        const swing=b-a-Math.sign(w)*.04;
        assert.ok(Math.abs(swing-2*(fringeAngle-a))<.00001);
        assert.ok(Math.abs(sin(swing))*.88*h<1);
    }
    const sideHair=calls.filter(p=>p[0]==="temple");
    assert.equal(sideHair.length,Math.abs(sy)<.01?0:1);
    if(sideHair.length)assert.equal(Math.sign(sideHair[0][3]),-Math.sign(sy));
    // Check the rendered grids against independent 3D points about the ear hinge.
    function check(name,ax,ay,u,v,z){
        const [,grid,n,rows]=calls.find(p=>p[0]===name);
        const j=2*n*ax+2*(n+1)*Math.floor(ay*rows), k=j+2*(n+1);
        ay=ay*rows%1;
        const x=(grid[j]*(1-ay)+grid[k]*ay)/16-hubX;
        const y=(grid[j+1]*(1-ay)+grid[k+1]*ay)/16-hubY;
        const dx=x*cos(a)+y*sin(a)-(u*cy+z*sy);
        const dy=y*cos(a)-x*sin(a)-(v*cn+(u*sy-z*cy)*sn);
        peak=Math.max(peak,Math.hypot(dx,dy));
    }
    for(const side of [-1,1]){
        const id=side<0?5:6;
        const x=bones[12*id+7]-hubX,y=bones[12*id+8]-hubY;
        assert.ok(Math.abs(x*cos(a)+y*sin(a)-side*46*cy)<.0001);
        assert.ok(Math.abs(y*cos(a)-x*sin(a)-side*46*sy*sn)<.0001);
        const z=32+36*(Math.sqrt(1-.4**2)-1),open=1-(i%8)/10;
        check(side<0?"eye-left":"eye",.5,.5,side*24,5,z+4*open);
        check(side<0?"eye-left":"eye",.5,0,side*24,5-13.44*open,z);
    }
    check("skin",.5,.5,0,-3,32);
    check("bangs",.5,.10,0,-55,32);
    check("smile",.5,.25,0,25,32);
    check("goggles",.5,.5,0,-51,46);
}
console.log("B1 maximum projected anchor error (px)",peak);
assert.ok(peak<.05); // Q4 vertex rounding: sqrt(2)/32 px

// A differently proportioned muzzle, independent ears and VG expressions.
bindRig(fox,fileURLToPath(new URL("./layers/",import.meta.url)));
for(const [name,buf] of Object.entries(art))names.set(buf,name);
c.fillOval=()=>{};
for(let i=0;i<360;i++){
    const t=i/60;
    calls.length=0;
    beginPose(c,t);
    fox.draw(t,2,0);
    assert.deepEqual(calls.map(p=>p[0]),["ear","ear","fox","paw","paw"]);
    assert.equal(bones.length,8*12);
    const yaw=.23*sin(1.48*t),roll=-.085+.08*sin(1.48*t);
    for(const id of [4,5,6,7]){
        assert.equal(bones[id*12],3);
        const x=bones[id*12+7]-bones[3*12+7],y=bones[id*12+8]-bones[3*12+8];
        const u=[-21,21,0,1][id-4],d=30*(Math.sqrt(1-(u/72)**2)-1);
        assert.ok(Math.abs(x*cos(roll)+y*sin(roll)-u*cos(yaw)-d*sin(yaw))<.0001);
    }
}
const contour={radius:60,depth:30};
assert.throws(()=>createPortrait({contour,layers:[{parent:"face",asset:"eye"}]}),/precede/);
assert.throws(()=>createPortrait({contour,layers:[{asset:"lock",temple:{anchor:"ear"}}]}),/anchor/);
assert.throws(()=>createPortrait({contour,layers:[{kind:"skin",asset:"skin",z:30},
    ...Array(12).fill({pair:true,asset:"ear"})]}),/24 bones/);
console.log("A2 360 poses and portrait constraints passed");
