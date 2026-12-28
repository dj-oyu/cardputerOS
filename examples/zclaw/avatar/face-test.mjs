// Run with Node. Inspect actual sprite placements before rasterization.
import {fileURLToPath} from "node:url";
import {readFileSync} from "node:fs";
import assert from "node:assert/strict";
import pilot from "./characters/avatar_sora.js";
import fox from "./characters/avatar_fox.js";
import jelly from "./characters/avatar_jelly.js";
import bunny from "./characters/avatar_rabbit.js";
import crt from "./characters/avatar_denjiro.js";
import fire from "./characters/avatar_bon.js";
import {cells,field} from "./shared/fire-field.js";
import cat from "./characters/avatar_cat.js";
import {broadcast,tune} from "./shared/cztv.js";
import {configureSky,period,localSeconds} from "./shared/city.js";
import {initStage} from "./shared/draw.js";
import {portrait as drawScene} from "./shared/motion.js";
import chibi,{chibis} from "./characters/Chibi.js";
import {createPortrait} from "./shared/portrait.js";
import {keys,createExpressionControl} from "./shared/expression.js";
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
    assert.equal(rows,name==="forearm"?2:name==="fingers"||name==="fox"?4:/^(eye|inward|outward|half|skin)/.test(name)?6:1);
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
    pilot.drawRange(t,m,blink);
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
console.log("avatar_sora maximum projected anchor error (px)",peak);
assert.ok(peak<.05); // Q4 vertex rounding: sqrt(2)/32 px

// Idle gaze changes the iris only. The two mirrored eyes move together.
const looks=new Set();
for(let i=0;i<60*46;i++){
    const t=i/60,b=pilot.blink(t);
    assert.ok(b>=0&&b<=1);
    calls.length=curves.length=0;
    beginPose(c,t);
    pilot.draw(t,pilot.restMouth,b);
    assert.ok(!calls.some(p=>p[0]==="smile"));
    const eyes=calls.filter(p=>/^(eye|inward|outward|half)/.test(p[0]));
    assert.equal(eyes.length,b>.87?0:2);
    if(eyes.length)looks.add(eyes.map(p=>p[0]).join("/"));
    assert.ok(Math.abs(Math.atan2(bones[10],bones[9]))<.11);
}
assert.deepEqual([...looks],["eye-left/eye","outward-left/inward","inward-left/outward"]);
console.log("avatar_sora idle gaze and blink passed");

const ctl=createExpressionControl();
const lips=[];
c.fillRect=(x,y,w,h,color)=>{if(color===0x722f46||color===0xff8889)lips.push([x,y,w,color])};
for(const args of [{key:"unknown"},{key:"wink",seconds:0},{key:"laugh",extra:true},null])
    assert.throws(()=>ctl.call(pilot,args,0));
assert.throws(()=>ctl.call({},{key:"wink"},0));
assert.equal(ctl.call(fox,{key:"wink"},0),"wink");
ctl.reset(fox);
for(const key of keys){
    ctl.call(pilot,{key,seconds:1},10);
    assert.equal(ctl.update(pilot,1009),key);
    for(const b of [0,.6,1]){
        calls.length=curves.length=0;
        beginPose(c,3);
        lips.length=0;
        pilot.draw(3,0,b);
        if(key==="puzzled"||key==="shock"){
            const rim=lips.filter(row=>row[3]===0x722f46);
            assert.equal(rim.length,10);
            assert.ok(rim.every(row=>row[2]>=3));
            assert.equal(rim[7][2]>rim[2][2],key==="puzzled");
            for(const [x,y,w,color] of lips)if(color===0xff8889){
                const row=rim.find(r=>r[1]===y);
                assert.ok(row[0]<x&&row[0]+row[2]>x+w);
            }
        }
        const eyes=calls.filter(p=>/^(eye|inward|outward|half)/.test(p[0]));
        assert.equal(eyes.length,b===1||key==="laugh"?0:key==="wink"?1:2,key);
        assert.ok(curves.every(row=>row.every(Number.isFinite)));
        pilot.draw(3,4,b);
        assert.ok(calls.some(p=>p[0]==="smile"),key);
    }
    assert.equal(ctl.update(pilot,1010),"calm");
}
console.log("avatar_sora expression keys, blinks, speech and reset passed");

// Measure the head in its own coordinate system, before roll. Compare with
// the identical idle beat so that breathing cannot pass as a gesture.
function headAt(t){
    calls.length=curves.length=0;
    beginPose(c,t);
    pilot.draw(t,0,0);
    const a=Math.atan2(bones[10],bones[9]);
    const x=bones[7*12+7]-bones[7],y=bones[7*12+8]-bones[8];
    return [a,x*cos(a)+y*sin(a),y*cos(a)-x*sin(a)];
}
pilot.setExpression("calm");
headAt(0);
const baseline=Array.from({length:121},(_,i)=>headAt(2+i/60));
for(const key of keys){
    pilot.setExpression(key);
    const delta=baseline.map((b,i)=>headAt(2+i/60).map((v,j)=>v-b[j]));
    assert.deepEqual(delta[0],[0,0,0]);
    assert.deepEqual(delta[120],[0,0,0]);
    if(["calm","puzzled","focus","deadpan"].includes(key))
        assert.ok(delta.flat().every(v=>v===0),key);
    else assert.ok(delta.some(([r,x,y])=>Math.abs(r)>.1||Math.hypot(x,y)>2),key);
    if(key==="wink")assert.ok(delta[20][0]>.18);
    if(key==="worry")assert.ok(delta[10][1]<-5&&delta[30][1]>5&&delta[50][1]<-1);
}
pilot.setExpression("wink");
headAt(5);
const tilted=headAt(5.35);
pilot.setExpression("worry");
assert.deepEqual(headAt(5.35),tilted);
const midShake=headAt(5.55);
pilot.setExpression("calm");
assert.deepEqual(headAt(5.55),midShake);
console.log("avatar_sora head gestures, idle return and interruption passed");

// A differently proportioned muzzle, independent ears and VG expressions.
bindRig(fox,fileURLToPath(new URL("./layers/",import.meta.url)));
const pawPixels=Buffer.from(art.paw);
const pawWidth=pawPixels.readUInt16LE(0);
for(let y=0;y<9;y++)for(let x=0;x<2;x++)
    assert.equal(pawPixels[7+4*(y*pawWidth+x)],0,"stray ink above paw");
const armSource=readFileSync(new URL("./layers/forearm.spr",import.meta.url));
const fingers=Buffer.from(art.fingers);
const stride=4*armSource.readUInt16LE(0);
assert.ok(fingers.subarray(4,4+13*stride).equals(armSource.subarray(4,4+13*stride)));
for(let row=13;row<=29;row++){
    const pos=4+row*stride;
    assert.ok(fingers.subarray(pos,pos+30*4).equals(armSource.subarray(pos,pos+30*4)));
}
assert.ok(fingers.subarray(-stride).every(x=>x===0));
for(let i=4;i<fingers.length;i+=4)
    assert.ok(Math.max(fingers[i],fingers[i+1],fingers[i+2])<=fingers[i+3]);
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
console.log("avatar_fox 360 poses and portrait constraints passed");
let deskAt;
c.fillRect=(x,y,w,h,color)=>{if(color===0x52251a)deskAt=calls.length};
function forepaws(t){
    deskAt=-1;
    calls.length=0;
    beginPose(c,t);
    fox.draw(t,0,0);
    const shaft=calls.findIndex(row=>row[0]==="forearm");
    if(shaft>=0){
        assert.ok(shaft<deskAt&&deskAt<=calls.findIndex(row=>row[0]==="fingers"));
        assert.ok(Math.abs(bones[7]-271)<=1.01,"elbow left the shoulder");
    }
    if(bones.length===60){
        for(let i=2;i<=4;i++){
            const j=i*12;
            assert.equal(bones[j],i-1);
            const dz=bones[j+7]-bones[j-5],dy=bones[j+8]-bones[j-4];
            assert.ok(Math.abs(Math.hypot(dz,dy)-[0,0,29,10,9][i])<.001);
        }
    }
    return calls.filter(row=>row[0]==="paw"||row[0]==="fingers");
}
const resting=forepaws(10);
fox.setExpression("wink");
assert.deepEqual(forepaws(11),resting);
for(const t of [11.83,12.53]){
    const [other,raised]=forepaws(t);
    const elbow=bones.slice(7,9);
    const raisedPitch=Math.atan2(bones[34],bones[33]);
    const [planted,folded]=forepaws(t+.35);
    const pitchDelta=Math.atan2(bones[34],bones[33])-raisedPitch;
    assert.ok(Math.abs(pitchDelta-(.90-14*Math.PI/180))<.005);
    // The start of the curl lies between two 60 Hz rig keys.
    assert.ok(Math.hypot(bones[7]-elbow[0],bones[8]-elbow[1])<.01);
    assert.deepEqual(other,resting[0]);
    assert.deepEqual(planted,resting[0]);
    assert.equal(raised[0],"fingers");
    assert.equal(folded[0],"fingers");
    // Bottom edge of the toes moves down and towards the chest.
    assert.ok(raised[1][45]<folded[1][45]&&folded[1][45]<16*resting[1][2]);
    assert.ok(folded[1][44]<raised[1][44]);
}
assert.deepEqual(forepaws(13.75),resting);
assert.deepEqual(forepaws(19),resting);
fox.setExpression("wink");
for(let i=0;i<=165;i++)forepaws(20+i/60);
console.log("avatar_fox double beckon and planted paw passed");

// The left paw stays planted. Count distinct strikes, including at the
// battery-saving cadence, rather than assuming every key is displayed.
for(const fps of [15,30,60]){
    fox.setExpression("laugh");
    let strikes=0,airborne=false;
    for(let i=0;i<=fps;i++){
        const [left,right]=forepaws(30+i/fps);
        assert.deepEqual(left,resting[0]);
        assert.equal(right[0],"paw");
        if(right[2]<resting[1][2]-4)airborne=true;
        if(airborne&&right[3]>resting[1][3]+.5){
            assert.ok(Math.abs(right[2]+right[4]/2-resting[1][2]-resting[1][4]/2)<1);
            strikes++;
            airborne=false;
        }
    }
    assert.equal(strikes,2);
    fox.setExpression("calm");
    assert.deepEqual(forepaws(31),resting);
}
fox.setExpression("laugh");
forepaws(32);
fox.setExpression("wink");
forepaws(33);
assert.equal(forepaws(34)[1][0],"fingers");
fox.setExpression("calm");
assert.deepEqual(forepaws(34.1),resting);
fox.reset();
assert.deepEqual(forepaws(35),resting);
for(const [key,count] of [["think",4],["focus",6],["shock",1]]){
    fox.setExpression(key);
    const hands=[];
    let prev=0;
    for(let i=0;i<24;i++){
        const paws=forepaws(40+i/15);
        const mask=(paws[0][2]<resting[0][2]-2?1:0)+(paws[1][2]<resting[1][2]-2?2:0);
        if(mask && mask!==prev)hands.push(mask);
        prev=mask;
    }
    assert.deepEqual(hands,key==="shock"?[3]:Array.from({length:count},(_,i)=>1+i%2));
    fox.setExpression("calm");
    assert.deepEqual(forepaws(42),resting);
}
globalThis.zclawMotion=false;
fox.setExpression("wink");
assert.deepEqual(forepaws(42),resting);
assert.deepEqual(forepaws(42.9),resting);
fox.setExpression("think");
assert.deepEqual(forepaws(43),resting);
assert.deepEqual(forepaws(43.15),resting);
delete globalThis.zclawMotion;
fox.reset();
console.log("avatar_fox desk strikes at 15/30/60 Hz and gesture replacement passed");
// Local ear keys exclude the head's changing roll. Even the longest
// random intervals must give at least two independent flicks in 15 s.
let flicks=0,lastFlick=-15;
for(let i=0;i<225;i++){
    forepaws(45+i/15);
    const delta=Math.max(Math.abs(bones[15]-.10),Math.abs(bones[27]+.10));
    if(delta>.08 && i-lastFlick>=15){flicks++;lastFlick=i}
}
assert.ok(flicks>=2 && flicks<=6);
globalThis.zclawMotion=false;
forepaws(60);
assert.ok(Math.abs(bones[15]-.10)<.001&&Math.abs(bones[27]+.10)<.001);
delete globalThis.zclawMotion;
fox.reset();
console.log("avatar_fox intermittent ear motion and pause passed");

bindRig(chibi,fileURLToPath(new URL("./layers/",import.meta.url)));
for(const [name,buf] of Object.entries(art))names.set(buf,name);
const armatures=new Set();
for(let i=0;i<chibis.length;i++){
    let buffer;
    for(let j=0;j<480;j++){
        calls.length=0;
        const t=j/59;
        beginPose(c,t);
        chibis[i](0,0,t);
        if(!buffer)buffer=bones.buffer;
        assert.equal(buffer,bones.buffer);
        assert.equal(calls.length,bones.length/12);
        for(const [name,...args] of calls)assert.ok(name&&args.every(Number.isFinite));
        if(i===0){
            assert.equal(bones[5*12],4);
            assert.ok(Math.abs(Math.hypot(bones[67]-bones[55],bones[68]-bones[56])-11)<.001);
        }
        if(i===2||i===4)assert.equal(calls.find(row=>row[0]==="miniDock")[5],0);
    }
    armatures.add(buffer);
}
assert.equal(armatures.size,6);
console.log("Six chibi rigs, 480 poses each, stable buffers and anchors passed");

// Exercise the 108px chat layout, including procedural skins without art.
let drawn=0;
function check(...args){
    for(const arg of args)assert.ok(arg!==undefined && (typeof arg!=="number"||Number.isFinite(arg)));
    drawn++;
}
const lcd={width:304,height:108,poseRig,clear:check,drawSprite:check,drawSpriteMesh:check,
    drawLine:check,drawImage:check,drawKeyed:check,drawIndexed:check,fillRect:check,strokeQuad:check,drawLabel:check,
    fillTriangle:check,fillCircle:check,fillOval:check};
globalThis.OffscreenCanvas=class {getContext(){return lcd}};
initStage();
for(const scene of [fox,jelly,bunny,crt,fire,cat]){
    if(scene.chatBackdrop)scene.backdrop=scene.chatBackdrop;
    bindRig(scene,fileURLToPath(new URL("./layers/",import.meta.url)));
    if(scene.parts)assert.ok(art,scene.id);
    for(const [index,daylight] of ["morning","day","evening","night"].entries()){
        configureSky({daylight});
        assert.equal(period,index);
        for(const key of keys){
            ctl.call(scene,{key},0);
            if(scene===bunny){
                const ids={calm:"A09",curious:"A02",think:"A12",puzzled:"A06",
                    happy:"A07",laugh:"A03",smug:"A11",wink:"A02B",focus:"A05",
                    shock:"A13",worry:"A14",deadpan:"A15"};
                assert.equal(bunny.motionId,ids[key]);
            }
            for(const t of [0,.33,1.32,2.75]){
                drawn=0;
                drawScene(scene,lcd,t,t===.33?3:0);
                assert.ok(drawn>1,scene.id+" "+daylight+" "+key);
            }
        }
    }
    if(scene===bunny){
        ctl.reset(scene);
        ctl.call(scene,{key:"worry",seconds:12},0);
        function sampleWave(t){
            drawScene(scene,lcd,t,0);
            // Compare world transforms, not the interpolation inputs.
            return Array.from(bones).filter((_,i)=>i%12>=7);
        }
        sampleWave(0);
        for(const stop of [2,4.5,7,9.5]){
            const held=sampleWave(stop);
            assert.deepEqual(sampleWave(stop+.25),held);
            assert.deepEqual(sampleWave(stop+.499),held);
            assert.notDeepEqual(sampleWave(stop+.8),held);
        }
        ctl.call(scene,{key:"deadpan",seconds:20},0);
        function sampleWall(t){
            drawScene(scene,lcd,t,0);
            return Array.from(bones);
        }
        const start=sampleWall(0),middle=sampleWall(4);
        assert.notDeepEqual(start,middle);
        assert.deepEqual(start,sampleWall(8));
        assert.deepEqual(middle,sampleWall(12));
        assert.deepEqual(start,sampleWall(16));
        ctl.update(scene,20000);
        assert.equal(scene.motionId,"A09");
    }
    ctl.reset(scene);
}
console.log("Six chat skins, four lighting periods and twelve expressions passed");

// A avatar_cat expression may expire while the fan or the reply is still on screen.
{
    let skin;
    globalThis.zclawCatFrame=id=>{skin=id;return true};
    try{
        cat.exchange(true,false);
        ctl.call(cat,{key:"think"},0);
        cat.backdrop(lcd,0);
        cat.backdrop(lcd,.6);
        assert.equal(skin,1);
        cat.exchange(false,true);
        ctl.call(cat,{key:"smug",seconds:1},1000);
        cat.backdrop(lcd,1);
        assert.equal(ctl.update(cat,2500),"calm");
        cat.exchange(false,false);
        cat.backdrop(lcd,3);
        cat.backdrop(lcd,4);
        assert.equal(skin,5);
        cat.backdrop(lcd,30);
        assert.equal(skin,5);
        ctl.call(cat,{key:"calm"},30000);
        cat.backdrop(lcd,30);
        cat.backdrop(lcd,31);
        assert.equal(skin,0);
    }finally{
        delete globalThis.zclawCatFrame;
    }
}

// A paused scene must not jitter or rebuild its random layout. Record only
// background commands, so movement of the character cannot mask a static sky.
for(const scene of [jelly,fire]){
    bindRig(scene,fileURLToPath(new URL("./layers/",import.meta.url)));
    const trace=[],ctx={...lcd};
    for(const name of ["drawImage","drawKeyed","drawSprite","drawSpriteMesh","fillTriangle","fillOval","strokeQuad","drawLine","fillRect"]){
        ctx[name]=(...args)=>trace.push([name,...args]);
    }
    function capture(t){
        trace.length=0;
        beginPose(ctx,t);
        scene.backdrop(ctx,t);
        return trace.slice();
    }
    for(const daylight of ["morning","day","evening","night"]){
        configureSky({daylight});
        const first=capture(1);
        assert.deepEqual(capture(1),first);
        assert.notDeepEqual(capture(3),first);
        assert.deepEqual(capture(1),first);
        assert.ok(first.some(([name])=>name===(scene===jelly?"strokeQuad":"drawKeyed")));
        if(scene===jelly){
            const sprites=first.filter(call=>call[0]==="drawSprite");
            assert.equal(sprites.length,3+16);
            const mask=new Uint8Array(sprites[0][1],4);
            const alpha=(x,y)=>mask[(y*16+x)*4+3];
            assert.ok(alpha(8,0)>alpha(8,8)&&alpha(8,8)>alpha(8,15));
            assert.ok(alpha(4,0)>0&&alpha(11,0)>0);
            assert.ok(alpha(3,0)<alpha(3,6));
            const later=capture(1.1).filter(call=>call[0]==="drawSprite");
            for(let i=3;i<sprites.length;i++){
                const d=Math.hypot(later[i][2]-sprites[i][2],later[i][3]-sprites[i][3]);
                assert.ok(d>0&&d<=1.91);
            }
            // Simulation steps must agree at both selectable display rates.
            function runSchool(fps){
                for(let i=0;i<fps;i++)capture(i/fps);
                return capture(1).filter(call=>call[0]==="drawSprite").slice(3);
            }
            assert.deepEqual(runSchool(15),runSchool(30));
        }else{
            // Only the three forest bands may draw from a shifted source.
            const bands=new Set();
            for(const [op,,x,y,sx,sy,w,h] of first){
                if(op!=="drawKeyed"&&op!=="drawImage")continue;
                if(x===sx){assert.equal(y,sy);continue}
                assert.equal(sy-y,70);
                assert.ok(sx===0||sx===152);
                assert.deepEqual([x,w,h],[104,152,10]);
                bands.add(y);
            }
            assert.deepEqual([...bands],[40,50,60]);
            // The out-of-focus leaves keep a bright rim and a dark base.
            const grass=first.filter(call=>call[0]==="drawSpriteMesh");
            const rgba=new Uint8Array(grass.at(-1)[1],4);
            for(let i=0;i<rgba.length;i+=4){
                assert.ok(Math.max(rgba[i],rgba[i+1],rgba[i+2])<=rgba[i+3]);
            }
            const tip=4*(3*20+11),base=4*(12*20+10);
            assert.ok(rgba[base+3]>200);
            assert.ok(rgba[tip+1]*rgba[base+3]>rgba[base+1]*rgba[tip+3]);
        }
    }
}
console.log("avatar_jelly and avatar_bon background motion, pause and rewind passed");

// Validate every projected triangle, including the small joints at the
// ends of the jellyfish's arms and the flame's fastest rising edge.
// The two runs share an identical noise tape. Verify a hot write pulse
// and exact continuity when a Worker takes over an existing grid.
{
    const noise=Int8Array.from({length:256},(_,i)=>(i*71%31)-15);
    const data=new Uint8Array(cells),warm=data.slice(),pixels=new Uint32Array(cells);
    const quiet=field(noise,data),active=field(noise,warm);
    let extra=0;
    for(let i=0;i<120;i++){
        quiet.step(i,0);active.step(i,24);
        quiet.shade(pixels);
        assert.equal(pixels[29*32+15]>>>24,255);
        for(let p=0;p<32*20;p++)extra+=warm[p]-data[p];
    }
    assert.ok(extra>0);
    const copy=data.slice(),resumed=field(noise,copy);
    quiet.step(120,0);resumed.step(120,0);
    assert.deepEqual(copy,data);
    assert.equal(new Set(pixels).size,6);
}
for(const scene of [jelly,fire]){
    bindRig(scene,fileURLToPath(new URL("./layers/",import.meta.url)));
    const buffers=new Set();
    let meshes=0,leftTufts=0,rightTufts=0,softTuft;
    const roots=[];
    const snapshot=[];
    lcd.drawSpriteMesh=(buf,xy,cols,rows)=>{
        buffers.add(xy);
        meshes++;
        const p=new Int16Array(xy),stride=2*(cols+1);
        if(scene===fire&&cols===1&&rows===4){
            const root=p.slice(16);
            if(!roots[meshes])roots[meshes]=root;
            assert.deepEqual(root,roots[meshes]);
        }
        if(scene===fire&&cols===1&&rows===4&&p[17]>108*16){
            if(!softTuft){
                softTuft=buf;
                assert.ok(new Uint32Array(buf,4).some(pixel=>(pixel>>>24)>0&&(pixel>>>24)<255));
            }
            assert.equal(buf,softTuft);
            assert.ok(p[1]>=81*16);
            const root=(p[16]+p[18])/32;
            if(root<31)leftTufts++;
            if(root>304-31)rightTufts++;
        }
        for(let y=0;y<rows;y++)for(let x=0;x<cols;x++)for(let k=0;k<2;k++){
            const a=(y+k)*stride+2*(x+k),b=a+(1-2*k)*2,d=a+(1-2*k)*stride;
            assert.ok((p[b]-p[a])*(p[d+1]-p[a+1])>(p[d]-p[a])*(p[b+1]-p[a+1]),
                scene.id+" inverted cell "+x+","+y);
        }
    };
    for(let i=0;i<1200;i++){
        if(i%100===0)scene.setExpression(keys[i/100]);
        if(scene===fire&&i===0){
            globalThis.zclawMotion=true;
            globalThis.zclawEditing=()=>false;
        }
        if(scene===fire&&i%100===10)globalThis.zclawEditing=()=>true;
        if(scene===fire&&i%100===75)globalThis.zclawEditing=()=>false;
        meshes=leftTufts=rightTufts=0;
        drawScene(scene,lcd,i/30,0);
        assert.equal(meshes,scene===jelly?7:19);
        if(scene===fire){
            assert.equal(leftTufts,3);
            assert.equal(rightTufts,3);
            assert.equal(bones.length,4*12);
            assert.equal(bones[7],158);
            assert.equal(bones[8],102);
            for(let j=1;j<=3;j++)assert.equal(bones[12*j],0);
        }else{
            assert.equal(bones.length,19*12);
            for(let arm=0;arm<6;arm++){
                const root=1+arm*3;
                assert.equal(bones[root*12],0);
                for(let j=root+1;j<=root+2;j++){
                    const p=j*12;
                    assert.equal(bones[p],j-1);
                    const length=Math.hypot(bones[p+7]-bones[p-5],bones[p+8]-bones[p-4]);
                    assert.ok(Math.abs(length-(41+4*cos(arm*2))/3)<.001);
                }
            }
        }
        if(i===0){
            for(const buf of buffers)snapshot.push(new Int16Array(buf).slice());
            drawScene(scene,lcd,0,0);
            let j=0;
            for(const buf of buffers)assert.deepEqual(new Int16Array(buf),snapshot[j++]);
        }
    }
    assert.equal(buffers.size,scene===jelly?7:2);
    if(scene===fire){delete globalThis.zclawMotion;delete globalThis.zclawEditing}
    console.log(scene.id,"1200 poses, mesh orientation and buffer reuse passed");
}
lcd.drawSpriteMesh=check;

// Each avatar_denjiro pupil is rasterized from top to bottom. Check the visible
// midpoint including pixel rounding and the extra roll in puzzled.
bindRig(crt);
const spans=[];
lcd.fillRect=(x,y,w,h,color)=>{
    if(color!==0x251012)return;
    const last=spans.at(-1);
    if(!last||y<=last.bottom)spans.push({top:y,bottom:y});
    else last.bottom=y;
};
for(const key of ["calm","puzzled","shock","focus"]){
    ctl.call(crt,{key},0);
    for(let i=0;i<120;i++){
        const t=i/12;
        if(Math.abs(t%3.17-1.32)<.18)continue;
        spans.length=0;
        drawScene(crt,lcd,t,0);
        assert.equal(spans.length,2);
        const [a,b]=spans;
        const delta=Math.abs(a.top+a.bottom-b.top-b.bottom)/2;
        assert.ok(delta<=2.5,key+" at "+t+"s: "+delta+" rows");
    }
}
console.log("avatar_denjiro pupil alignment passed");
ctl.call(crt,{key:"calm"},0);
function pupilHeights(t){
    spans.length=0;
    drawScene(crt,lcd,t,0);
    assert.equal(spans.length,2);
    return spans.map(({top,bottom})=>bottom-top+1);
}
const closeEyes=pupilHeights(0),farEyes=pupilHeights(2.4);
for(let i=0;i<2;i++)assert.ok(closeEyes[i]>farEyes[i]);
console.log("avatar_denjiro pupil heights in LCD rows, near / far",closeEyes,farEyes);

// Exercise the fluid motion with uneven frame times, a pause, and a rewind.
const glassRows=[];
lcd.fillRect=(x,y,w,h,color)=>{
    if(color===0xfff4da||color===0x251012)glassRows.push(x,y,w,h);
};
function glassFrame(t){
    glassRows.length=0;
    drawScene(crt,lcd,t,0);
    assert.ok(glassRows.length&&glassRows.every(Number.isFinite));
    return glassRows.slice();
}
const still=glassFrame(0);
for(const t of [.05,.17,.29,.52,.94,1.19,1.57,2.16,2.24,2.51,3.03,3.51,4.23,4.8]){
    const frame=glassFrame(t);
    assert.deepEqual(glassFrame(t),frame);
}
assert.deepEqual(glassFrame(0),still);
const resumed=glassFrame(48);
glassFrame(0);
assert.deepEqual(glassFrame(48),resumed);
console.log("avatar_denjiro fluid redraw and resume passed");

// Check the halo behind the face, including closed eyes and a held expression.
const bands=new Set();
lcd.fillRect=lcd.strokeQuad=lcd.fillOval=(...args)=>bands.add(args.at(-1));
function checkGlow(t,expected){
    bands.clear();
    drawScene(crt,lcd,t,0);
    assert.ok(bands.has(expected),"missing CRT glow at "+t);
    assert.ok(bands.has(0xd34c26)&&bands.has(0x786ac2),"missing CRT fringes");
    const peak=expected===0xc8451c;
    assert.equal(bands.has(0x165063),peak,"spectral rim");
    assert.equal(bands.has(0x70e6bf),peak,"diffraction rays");
}
for(const key of ["shock","laugh","wink"]){
    crt.setExpression("calm");
    crt.setExpression(key);
    checkGlow(1,0x9c3a0b);
    checkGlow(1.13,0xc8451c);
    crt.setExpression(key);
    checkGlow(1.81,0x9c3a0b);
    checkGlow(1.94,0x9c3a0b);
}
globalThis.zclawMotion=false;
crt.setExpression("shock");
checkGlow(2,0x9c3a0b);
checkGlow(2.13,0x9c3a0b);
delete globalThis.zclawMotion;
console.log("avatar_denjiro glow peak, decay, hold and pause passed");

// The single reflection stays fixed while the face moves.
const tubeLayers=[];
lcd.drawSprite=(buf,x,y,w,h)=>tubeLayers.push({buf,x,y,w,h,pixels:Buffer.from(new Uint8Array(buf))});
function tubeFrame(t){
    tubeLayers.length=0;
    drawScene(crt,lcd,t,0);
    return tubeLayers.slice();
}
crt.setExpression("calm");
const windows=new Set();
const sweep=tubeFrame(0)[0].pixels;
const strength=y=>sweep[7+8*y];
assert.equal(strength(0),0);
assert.equal(strength(1),86);
assert.equal(strength(18),23);
assert.equal(strength(36),0);
for(let y=2;y<=36;y++)assert.ok(strength(y)<=strength(y-1));
for(const time of ["morning","day","evening","night"]){
    configureSky({daylight:time});
    const [bar,mask,pane]=tubeFrame(1);
    const [moved,shade,fixed]=tubeFrame(3);
    assert.equal(mask.buf,shade.buf);
    assert.deepEqual(mask,shade);
    const opacity=(x,y)=>mask.pixels[7+4*(44*y+x)];
    assert.equal(opacity(21,7),0);
    assert.equal(opacity(0,0),opacity(43,15));
    assert.ok(opacity(0,0)>opacity(0,7)&&opacity(0,7)>0);
    assert.equal(pane.buf,fixed.buf);
    assert.deepEqual(pane,fixed);
    assert.equal(bar.buf,moved.buf);
    const peak=b=>{
        const a=Array.from({length:79},(_,i)=>b.pixels[7+8*i]);
        return a.indexOf(Math.max(...a));
    };
    assert.ok(peak(bar)-peak(moved)>=9);
    assert.deepEqual(tubeFrame(1+50/3)[0].pixels,bar.pixels);
    windows.add(pane.pixels.toString("hex"));
    const {pixels}=pane;
    for(let i=4;i<pixels.length;i+=4)
        assert.ok(Math.max(pixels[i],pixels[i+1],pixels[i+2])<=pixels[i+3]);
    globalThis.zclawMotion=false;
    assert.deepEqual(tubeFrame(10),[mask,pane]);
    delete globalThis.zclawMotion;
}
assert.equal(windows.size,4);
console.log("avatar_denjiro rolling band, vignette, fixed glass, four periods and pause passed");

// One mask row is reused for every fourth LCD row, including the mouth.
let scanY=22,scanTable;
lcd.drawIndexed=(src,x,y,sx,sy,w,h,lut)=>{
    assert.deepEqual([x,y,sx,sy,w,h],[6,scanY,0,0,292,1]);
    scanY+=4;
    if(scanTable)assert.equal(scanTable,lut);
    scanTable=lut;
};
function checkScan(t,peak){
    scanY=22;
    drawScene(crt,lcd,t,0);
    assert.equal(scanY,106);
    const lut=new Uint8Array(scanTable);
    assert.equal(lut.length,128);
    for(const [start,n] of [[0,32],[32,64],[96,32]]){
        for(let i=0;i<n;i++){
            const value=lut[start+i];
            assert.ok(value<n&&(!i||value>=lut[start+i-1]));
            if(peak)assert.equal(value,i);
        }
        if(!peak){
            assert.equal(lut[start+n/2],Math.round(n*.32));
            assert.equal(lut[start+n-1],Math.round((n-1)*.85));
        }
    }
}
crt.setExpression("shock");
checkScan(20,false);
checkScan(20.13,true);
checkScan(21,false);
console.log("avatar_denjiro RGB565 scanline curves, peak and recovery passed");

// All local schedule boundaries, including the midnight continuation.
const selected=[2,4,7,9,10,11,12,13,14,15,16,17,19,20,24,25,26,27,30];
const adIds=selected.slice(12),seen=new Set();
for(let sec=0;sec<86400;sec++){
    const id=tune(sec,true);
    seen.add(id);
    const quiet=tune(sec,false);
    assert.ok(!adIds.includes(quiet));
    assert.equal(id,sec%300>=285?adIds[Math.floor(sec/300)%7]:quiet);
}
assert.deepEqual([...seen].sort((a,b)=>a-b),selected);
assert.equal(tune(0,true),15);
assert.equal(tune(30*60,true),16);
assert.equal(tune(12*3600-1,false),4);
assert.equal(tune(12*3600,true),7);
assert.equal(tune(16*3600-1,false),9);
assert.equal(tune(16*3600,true),10);
assert.equal(tune(17*3600-1,false),10);
configureSky({daylight:"auto",localMs:17*3600000});
assert.equal(tune(localSeconds(),true),11);
let painted=0,blits=0;
function paintCall(...args){
    assert.ok(args.every(Number.isFinite));
    painted++;
}
const tvStage={fillOval:paintCall,fillTriangle:paintCall,strokeQuad:paintCall,
    drawLine:paintCall,fillRect:paintCall};
const tvCtx={drawKeyed(src){assert.equal(src,tvStage);blits++}};
for(const id of selected){
    painted=blits=0;
    broadcast(tvCtx,tvStage,id,0);
    assert.ok(painted>0);
    const cost=painted;
    broadcast(tvCtx,tvStage,id,.1);
    assert.equal(painted,cost);
    broadcast(tvCtx,tvStage,id,.125);
    assert.ok(painted>cost);
    assert.equal(blits,24);
}
// A full BASIC 101 cycle, including the handoff to the drawing lesson.
let screen=[];
const lessonStage={...tvStage,fillRect(...args){
    paintCall(...args);
    assert.ok(args[2]>0 && args[3]>0);
    screen.push(args);
}};
const lessonCtx={drawKeyed(src){assert.equal(src,lessonStage)}};
function lessonFrame(tick){
    screen=[];
    broadcast(lessonCtx,lessonStage,10,tick/8);
    return screen;
}
const firstLesson=lessonFrame(0);
for(let tick=1;tick<192;tick++){
    const frame=lessonFrame(tick);
    if(tick===96)assert.notDeepEqual(frame,firstLesson);
}
assert.deepEqual(lessonFrame(192),firstLesson);
console.log("CZ-TV 24h schedule, 19 shots, ad breaks and 8 Hz cache passed");
