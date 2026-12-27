// Guest-only diagnostic. Load the real worker and modify only the in-memory
// copy. Two producers, deterministic input and no UI reader or frame join.
import {Worker} from "node:worker_threads";
import {readFileSync} from "node:fs";
const {copy,now}=globalThis.__czWorkers;
const source=readFileSync("/sd/zclaw/shared/rig-worker.js","utf8").replace(/\r/g,"");
function asset(name){
    const b=readFileSync("/sd/layers/"+name+".spr"),out=new SharedArrayBuffer(b.byteLength);
    copy(b.buffer,b.byteOffset,out,0,b.byteLength);
    return out;
}
const assets=[{tentacle:asset("tentacle"),dome:asset("dome")},{flame:asset("flame")}];
const tape=new SharedArrayBuffer(1024),noise=new Float32Array(tape);
for(let i=0;i<256;i++)noise[i]=((i*73+19)%255)/127-1;
const control=new SharedArrayBuffer(32);
const slots=[new SharedArrayBuffer(83040),new SharedArrayBuffer(83040)];
function instrument(mode){
    let s=source;
    function edit(a,b){
        if(!s.includes(a))throw Error("rig-worker source drift: "+a);
        s=s.replace(a,b);
    }
    edit("while(true){",`
const stamp=performance.now;
const times=new Float64Array(31*8);
let ts,keysDone,rigDone,meshTime,clearDone,bodyDone,commitDone;
for(let sample=-8;sample<31;sample++){
    meshTime=0;
    ts=stamp();`);
    edit("1+Math.floor((now()-epoch)*fps/1000)","sample+9");
    edit("if(!sleepUntil(epoch+gen*1000/fps))break;",`
    const end=stamp();
    if(sample>=0){
        const j=sample*8;
        times[j]=end-ts;
        ${mode==="stages"?`
        times[j+1]=clearDone-ts;
        times[j+2]=keysDone-clearDone;
        times[j+3]=rigDone-keysDone;
        times[j+4]=bodyDone-rigDone-meshTime;
        times[j+5]=meshTime;
        times[j+6]=commitDone-bodyDone;
        times[j+7]=end-commitDone;`:""}
    }
    if(!sleepUntil(ts+1000/fps))throw Error("interrupted");
}
const stats=[];
for(let j=0;j<${mode==="stages"?8:1};j++){
    const col=[];
    for(let i=0;i<31;i++)col.push(R(times[8*i+j]*1000));
    col.sort((a,b)=>a-b);
    stats.push(col[15],col[29]);
}
require("worker_threads").parentPort.postMessage(stats);
if(false){`);
    const body="if(jelly)jellyBody(t);else fireBody(t);";
    const commit="c.commit(frames,96+k*128*54*4);";
    if(mode==="stages"){
        edit("c.clear();","c.clear();clearDone=stamp();");
        edit("c.poseRig(rows.buffer,frame-base);","keysDone=stamp();c.poseRig(rows.buffer,frame-base);rigDone=stamp();");
        for(const call of ["c.drawSpriteMesh(art.tentacle,mesh.buffer,1,3,i%2===0);",
                           "c.drawSpriteMesh(art[key],xy.buffer,cols,rows,false)"]){
            edit(call,"const mark=stamp();"+call+";meshTime+=stamp()-mark;");
        }
        edit(body,body+"bodyDone=stamp();");
        edit("Atomics.store(words","commitDone=stamp();Atomics.store(words");
    }
    if(mode==="empty"||mode==="publish")edit(body,"");
    if(mode==="empty"||mode==="noCommit")edit(commit,"");
    if(mode==="single"||mode==="flatSingle"){
        edit("keys(0,base/60);","keys(0,t);");
        edit("keys(1,(base+1)/60);","");
        edit("c.poseRig(rows.buffer,frame-base);","c.poseRig(rows.buffer,0);");
    }
    if(mode==="inline"){
        edit("scale*faceX(x,y)","scale*(face[1]+fc*face[4]*x-fs*face[5]*y)");
        edit("scale*faceY(x,y)","scale*(face[2]+fs*face[4]*x+fc*face[5]*y)");
    }
    if(mode==="flat"||mode==="flatSingle"||mode==="cached"){
        edit("point(i,j,x,y){","xy,point(i,j,x,y){");
        for(const [grid,call,x,y] of [
            ["bell","bell.point(i,j,51.5*u+v*v*(3*crown+4*u*squeeze),\n                31.5*v+(v>0?wave*v*v:3*crown*v*v));",
             "51.5*u+v*v*(3*crown+4*u*squeeze)","31.5*v+(v>0?wave*v*v:3*crown*v*v)"],
            ["fireSkin","fireSkin.point(i,j,x+wave+weight*(dx*ca+dy*sa),\n                y+rise*(dy*ca-dx*sa));",
             "x+wave+weight*(dx*ca+dy*sa)","y+rise*(dy*ca-dx*sa)"]
        ]){
            const loop=grid==="bell"?"for(let i=0;i<=8;i++){":"for(let j=0;j<=10;j++){";
            edit(loop,`const points=${grid}.xy,ox=face[1],oy=face[2],xx=fc*face[4],xy=-fs*face[5],yx=fs*face[4],yy=fc*face[5];`+loop);
            edit(call,`
            const px=${x},py=${y},n=2*(j*9+i);
            points[n]=R(16*(offset-left+scale*(ox+xx*px+xy*py)));
            points[n+1]=R(16*(scale*(oy+yx*px+yy*py)-54*band));`);
        }
        if(mode==="cached"){
            edit("const ca=r[9],sa=r[10];",`
                const sx=[],sy=[];
                for(let i=0;i<=8;i++){
                    const f=Math.min(1,abs(i-4)/2.5),p=i<4?19:43;
                    const dx=r[31]-r[7]+(r[p]-r[31])*f,dy=r[32]-r[8]+(r[p+1]-r[32])*f;
                    sx[i]=dx*r[9]+dy*r[10];sy[i]=dy*r[9]-dx*r[10];
                }`);
            const a=s.indexOf("const x=6.75"),b=s.indexOf("const weight=rise",a);
            if(a<0||b<0)throw Error("flame source drift");
            s=s.slice(0,a)+"const x=6.75*(i-4);"+s.slice(b);
            edit("weight*(dx*ca+dy*sa)","weight*sx[i]");
            edit("rise*(dy*ca-dx*sa)","rise*sy[i]");
        }
    }
    if(mode==="noNoise")edit("function current(time,channel=0){","function current(time,channel=0){return 0;");
    return s;
}
const modes=["base","stages","publish","empty","noCommit","single","inline","flat","cached","flatSingle","noNoise","base"];
// After both producers have exited, compare all three final generations of
// the two bands (face, sequence and pixels). Never time the comparison.
const reference=[[],[]],scratch=new Uint32Array(83040/4);
function compare(mode,scene){
    if(!["base","inline","flat","cached"].includes(mode))return;
    for(let band=0;band<2;band++){
        copy(slots[band],0,scratch.buffer,0,83040);
        const ref=reference[scene][band];
        if(!ref){
            reference[scene][band]=scratch.slice();
            continue;
        }
        for(let i=0;i<scratch.length;i++)if(ref[i]!==scratch[i])
            throw Error("raster mismatch "+mode+" "+scene+" "+band+" "+i);
    }
}
let seq=0;
function launch(){
    if(seq===modes.length*2){console.log("RIG_PROFILE_OK");return}
    const jelly=seq%2===0,mode=modes[seq>>1],code=instrument(mode);
    seq++;
    let ended=0;
    new Int32Array(control).fill(0);
    for(let band=0;band<2;band++){
        const worker=new Worker(code,{eval:true,workerData:{
            jelly,band,fps:30,start:1.375,epoch:now(),control,frames:slots[band],texture:assets[jelly?0:1],tape
        }});
        let received=false;
        worker.on("message",m=>{
            received=true;
            console.log("RPROF",seq,jelly?"avatar_jelly":"avatar_bon",band,mode,m.join(","));
        });
        worker.on("exit",rc=>{
            if(rc||!received)throw Error("profile failed "+mode+" "+rc);
            if(++ended===2){compare(mode,jelly?0:1);launch()}
        });
    }
}
launch();
