import {readFileSync,existsSync} from "node:fs";
import {c,target,cache,bg,W,oval} from "./draw.js";
import {randomBelow} from "./clouds.js";

// Sample a continuous current at any time, including delayed joint keys.
// A fixed tape keeps a paused scene still and avoids RNG calls per frame.
export function createFlow(){
    const tape=new Float32Array(256);
    let ready=false;
    const sample=(time,channel=0)=>{
        if(!ready){
            for(let i=0;i<tape.length;i++)tape[i]=randomBelow(255)/127-1;
            ready=true;
        }
        const i=Math.floor(time),f=time-i,j=(i+37*channel)&255;
        return tape[j]+(tape[(j+1)&255]-tape[j])*f*f*(3-2*f);
    };
    sample.tape=tape;
    return sample;
}

// The experimental resident renderer publishes the face anchor with its pixels.
// Send immutable assets only at startup. A zero result keeps the JS fallback.
let autoPose=null, samples=0;
let workerScene=null;

function startBands(t,flow,jelly){
    // End the notification-mode measurement and give its two slots back.
    zclawWorkerFrame(0,0);
    const {Worker,copy,now}=globalThis.__czWorkers;
    const share=buffer=>{
        const result=new SharedArrayBuffer(buffer.byteLength);
        copy(buffer,0,result,0,buffer.byteLength);
        return result;
    };
    flow(0);
    const tape=share(flow.tape.buffer);
    const texture=jelly?{tentacle:share(art.tentacle),dome:share(art.dome)}:{flame:share(art.flame)};
    const control=new SharedArrayBuffer(8*4),status=new Int32Array(control);
    const bytes=128*54*4;
    const frames=[new SharedArrayBuffer(96+bytes*3),new SharedArrayBuffer(96+bytes*3)];
    const fps=globalThis.zclawFps||15;
    const lead=fps===30?22:30,epoch=now()-lead;
    frames.forEach((buffer,band)=>new Worker("/sd/zclaw/shared/rig-worker.js",{workerData:{
        jelly,band,fps,epoch,start:t-lead/1000,control,frames:buffer,texture,tape
    }}));
    const sprite=new ArrayBuffer(4+bytes*2);
    new Uint16Array(sprite,0,2).set([128,108]);
    const anchor=new Float32Array(7),other=new Float32Array(7);
    const genTop=new Int32Array(frames[0]),genBottom=new Int32Array(frames[1]);
    let shown=0;
    return function(){
        const gen=Math.min(Atomics.load(status,0),Atomics.load(status,1)),k=gen%3;
        if(gen>shown && Atomics.compareExchange(status,2+k,0,1)===0){
            if(Atomics.compareExchange(status,5+k,0,1)===0){
                const index=8*k+7;
                if(Atomics.load(genTop,index)===gen && Atomics.load(genBottom,index)===gen){
                    copy(frames[0],32*k,anchor.buffer,0,28);
                    copy(frames[1],32*k,other.buffer,0,28);
                    for(let i=0;i<7;i++)if(anchor[i]!==other[i])throw Error("Worker pose mismatch");
                    copy(frames[0],96+k*bytes,sprite,4,bytes);
                    copy(frames[1],96+k*bytes,sprite,4+bytes,bytes);
                    shown=gen;
                }
                Atomics.store(status,5+k,0);
            }
            Atomics.store(status,2+k,0);
        }
        if(!shown)return null;
        c.drawSprite(sprite,jelly?208:158,54,128,108);
        faceFrame(anchor[1],anchor[2],anchor[3],anchor[4],anchor[5]);
        zclawWorkerFrame(shown,R(1000*(now()-epoch-(shown-1)*1000/fps)));
        return anchor;
    };
}
export function residentPose(t,flow,jelly,expression){
    if(c.height!==108 || expression!=="calm")return null;
    if(typeof zclawWorkerFrame==="function"){
        if(++samples<78)return null;
        if(!workerScene)workerScene=startBands(t,flow,jelly);
        return workerScene();
    }
    if(typeof zclawRigFrame!=="function")return null;
    if(++samples<78)return null;
    if(!autoPose){
        flow(0);
        autoPose=new Float32Array(7);
        autoPose[0]=t;
        zclawRigFrame(jelly?19:4,autoPose.buffer,flow.tape.buffer,
            jelly?art.dome:art.flame,jelly?art.tentacle:art.plume);
    }
    autoPose[0]=0;
    zclawRigFrame(0,autoPose.buffer);
    if(!autoPose[0])return null;
    faceFrame(autoPose[1],autoPose[2],autoPose[3],autoPose[4],autoPose[5]);
    return autoPose;
}

// Reuse the same Q4 mesh for every frame. Coordinates are local to faceFrame.
export function createSkinGrid(key,cols,rows){
    const xy=new Int16Array(2*(cols+1)*(rows+1));
    return {
        point(i,j,x,y){
            const k=2*(j*(cols+1)+i);
            xy[k]=R(16*(offset+scale*faceX(x,y)));
            xy[k+1]=R(16*scale*faceY(x,y));
        },
        // A one-cell ribbon shares a single transform across each row.
        span(j,x,y,r){
            const k=j*4,a=16*scale*fc*fw,b=16*scale*fs*fw;
            const cx=16*(offset+scale*fx)+a*x-16*scale*fs*fh*y;
            const cy=16*scale*fy+b*x+16*scale*fc*fh*y;
            xy[k]=R(cx-a*r); xy[k+1]=R(cy-b*r);
            xy[k+2]=R(cx+a*r); xy[k+3]=R(cy+b*r);
        },
        draw(){c.drawSpriteMesh(art[key],xy.buffer,cols,rows,false)}
    };
}
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;
// The backdrop is immutable. A part has its own local attachment (ax,ay),
// parent rotation and optional hinge. Positive depth travels towards the gaze.
let scale=1,offset=0,headX=0,headY=0,roll=0,yaw=0,nod=0;
export let art=null;
let baseSize=0;
function readLayer(path){
    const data=readFileSync(path);
    if(data.byteOffset===0&&data.byteLength===data.buffer.byteLength)return data.buffer;
    return data.buffer.slice(data.byteOffset,data.byteOffset+data.byteLength);
}
export function bindRig(scene,root="/sd/layers/"){
    art=null;
    baseSize=0;
    if(!scene.parts)return;
    const plate=scene.backdrop?null:scene.id;
    if((plate||scene.asset)&&!existsSync(root+(plate||scene.asset)+".spr"))return;
    const set=plate?{plate:readLayer(root+plate+".spr")}:{};
    for(const key of scene.parts)set[key]=readLayer(root+key+".spr");
    if(scene.prepare)scene.prepare(set,root);
    if(scene.reset)scene.reset(scene);
    art=set;
}
function setHead(x,y,angle=roll){
    headX=x;headY=y;roll=angle;
}
function sprite(key,x,y,w,h,angle=0,ax=.5,ay=.5,split=0){
    const dx=(.5-ax)*w,dy=(.5-ay)*h;
    c.drawSprite(art[key],offset+scale*(x+dx*cos(angle)-dy*sin(angle)),
        scale*(y+dx*sin(angle)+dy*cos(angle)),w*scale,h*scale,angle,split);
}
// Orthographic elliptical cylinder, anchored at the centre of its front.
// A straight cylinder needs two vertex rows. Optional row weights control
// how much of the near-side silhouette opens at each height.
export function createCylinder(radius,depth,cols=12,profile=null){
    if(!(radius>0 && depth>=0 && Number.isInteger(cols) && cols>0 && cols<=96))
        throw RangeError("Cylinder dimensions");
    const rows=profile?profile.length-1:1;
    if(rows<1||rows>64)throw RangeError("Cylinder profile");
    const stride=2*(cols+1),grid=new Int16Array((rows+1)*stride);
    let sy=0,cy=1,sn=0,cn=1;
    function turn(angle,pitch){
        sy=sin(angle);cy=cos(angle);sn=sin(pitch);cn=cos(pitch);
    }
    function z(u){return depth*(sqrt(max(0,1-u*u/(radius*radius)))-1)}
    // u0 is the bone's rest X on the common surface. Subtract it once:
    // the rig already contributed that translation in the parent frame.
    function draw(key,x,y,w,h,a,u0=0,ay=.5,hingeDepth=0){
        if(!sy && !sn){sprite(key,x,y,w,h,a,.5,ay);return}
        h*=cn;
        const ca=cos(a)*scale,sa=sin(a)*scale;
        const ox=offset+scale*x,oy=scale*y;
        for(let i=0;i<=cols;i++){
            const u=u0+abs(w)*(i/cols-.5),d=z(u);
            const dx=u*cy+d*sy-u0,dy=(u*sy-d*cy)*sn-ay*h;
            let sideX=0,sideY=0;
            if(hingeDepth && u*sy<0){
                // On the near side the visible outline moves from the front
                // surface toward the tangent at the ear. Keep the centre rigid.
                const q=min(1,abs(u/w)/.46);
                const f=q*q;
                sideX=f*(u*(1-cy)-(hingeDepth+d)*sy);
                // Fade pitch correction at centre so the two cheeks exchange
                // visibility continuously when yaw crosses zero.
                sideY=-f*min(1,abs(sy)*3)*(u*sy-(hingeDepth+d)*cy)*sn;
            }
            const sx=ox+ca*dx-sa*dy,sv=oy+sa*dx+ca*dy;
            const ex=ca*sideX-sa*sideY,ey=sa*sideX+ca*sideY;
            for(let row=0;row<=rows;row++){
                const j=i*2+row*stride,f=profile?profile[row]:1,v=h*row/rows;
                grid[j]=R(16*(sx-sa*v+ex*f));
                grid[j+1]=R(16*(sv+ca*v+ey*f));
            }
        }
        c.drawSpriteMesh(art[key],grid.buffer,cols,rows,w<0);
    }
    function lid(x,y,a,u0,width){
        faceFrame(x,y,a);
        for(let i=-width;i<=width;i++){
            const u=u0+i,d=z(u);
            faceOval(u*cy+d*sy-u0,(u*sy-d*cy)*sn+4*cn*i*i/(width*width),1.5,1.6,0x161639);
        }
    }
    return {turn,draw,lid,z};
}
// A shallow spherical cap inside a fixed lid. Sample its height once;
// mirror the UVs only, so both pupils travel in the same world direction.
export function createEye(surface,radius,rise,width=32){
    const nx=8,ny=6,grid=new Int16Array((nx+1)*(ny+1)*2);
    const cap=new Float32Array((nx+1)*(ny+1));
    for(let j=0;j<=ny;j++)for(let i=0;i<=nx;i++){
        const u=(i/nx-.5)*width,v=(j/ny-.5)*width;
        cap[j*(nx+1)+i]=max(0,sqrt(max(0,radius*radius-u*u-v*v))-radius+rise);
    }
    function draw(key,x,y,w,h,a,u0,yaw,pitch,open){
        if(!yaw&&!pitch){sprite(key,x,y,w,h,a);return}
        const ca=cos(a)*scale,sa=sin(a)*scale;
        const ox=offset+scale*x,oy=scale*y,sy=sin(yaw),cy=cos(yaw),sn=sin(pitch),cn=cos(pitch);
        for(let i=0;i<=nx;i++){
            const u=u0+abs(w)*(i/nx-.5),base=surface.z(u);
            for(let j=0;j<=ny;j++){
                const k=j*(nx+1)+i,d=base+cap[k]*open;
                const dx=u*cy+d*sy-u0,dy=(u*sy-d*cy)*sn+(j/ny-.5)*h*cn;
                grid[2*k]=R(16*(ox+ca*dx-sa*dy));
                grid[2*k+1]=R(16*(oy+sa*dx+ca*dy));
            }
        }
        c.drawSpriteMesh(art[key],grid.buffer,nx,ny,w<0);
    }
    return {draw};
}
function joint(key,x,y,z,w,h,hinge=0,ax=.5,ay=.5){
    const dx=x*cos(yaw)+z*sin(yaw),dy=y-z*sin(nod);
    sprite(key,headX+dx*cos(roll)-dy*sin(roll),headY+dy*cos(roll)+dx*sin(roll),
        w*(1-x*sin(yaw)/250),h,roll+hinge,ax,ay);
}
function ellipse(x,y,w,h,color){
    oval(offset+scale*x,scale*y,max(1,R(scale*w)),max(1,R(scale*h)),color);
}
// A face has exactly one transform. No yaw, depth or gaze offsets on its children.
let fx,fy,fa,fc,fs,fw,fh;
function faceFrame(x,y,angle,sx=1,sy=1){
    fx=x;fy=y;fa=angle;fc=cos(angle);fs=sin(angle);fw=sx;fh=sy;
}
function faceX(x,y){return fx+fc*fw*x-fs*fh*y}
function faceY(x,y){return fy+fs*fw*x+fc*fh*y}
// Convex eye outlines in face space. Reuse the projected vertices across
// both eyes and all colour layers. Sample at pixel centres.
const outline=new Float32Array(32);
export function faceShape(path,x,y,w,h,color){
    let top=Infinity,bottom=-Infinity;
    for(let i=0;i<path.length;i+=2){
        const u=x+w*path[i],v=y+h*path[i+1];
        outline[i]=offset+scale*faceX(u,v);
        const py=outline[i+1]=scale*faceY(u,v);
        top=min(top,py); bottom=max(bottom,py);
    }
    for(let row=R(top);row<R(bottom);row++){
        const at=row+.5;
        let l=Infinity,r=-Infinity;
        for(let i=0,j=path.length-2;i<path.length;j=i,i+=2){
            const a=outline[j+1],b=outline[i+1];
            if((a>at)===(b>at))continue;
            const px=outline[j]+(outline[i]-outline[j])*(at-a)/(b-a);
            l=min(l,px);r=max(r,px);
        }
        if(R(r)>R(l))c.fillRect(R(l),row,R(r)-R(l),1,color);
    }
}
function faceSprite(key,x,y,w,h,ax=.5,ay=.5){
    sprite(key,faceX(x,y),faceY(x,y),fw*w,fh*h,fa,ax,ay);
}
export function faceStroke(x,y,u,v,ex,ey,width,color){
    c.strokeQuad(offset+scale*faceX(x,y),scale*faceY(x,y),
        offset+scale*faceX(u,v),scale*faceY(u,v),
        offset+scale*faceX(ex,ey),scale*faceY(ex,ey),width*scale,color);
}
// Split a two-tone trim at t with de Casteljau, in the current bone frame.
export function faceTrim(x,y,u,v,ex,ey,t,outer,inner,ink,first,last){
    const ax=offset+scale*faceX(x,y),ay=scale*faceY(x,y);
    const bx=offset+scale*faceX(u,v),by=scale*faceY(u,v);
    const dx=offset+scale*faceX(ex,ey),dy=scale*faceY(ex,ey);
    const lx=ax+(bx-ax)*t,ly=ay+(by-ay)*t;
    const rx=bx+(dx-bx)*t,ry=by+(dy-by)*t;
    const mx=lx+(rx-lx)*t,my=ly+(ry-ly)*t;
    c.strokeQuad(ax,ay,bx,by,dx,dy,outer*scale,ink);
    c.strokeQuad(ax,ay,lx,ly,mx,my,inner*scale,first);
    c.strokeQuad(mx,my,rx,ry,dx,dy,inner*scale,last);
}
function faceOval(x,y,w,h,color){
    const cx=faceX(x,y),cy=faceY(x,y);
    w*=fw;h*=fh;
    if(abs(fs)<.001 || abs(w-h)<.5){
        ellipse(cx,cy,w,h,color);
        return;
    }
    // Scan-convert a rotated ellipse around its transformed centre.
    const r2=w*w*fs*fs+h*h*fc*fc, r=sqrt(r2);
    const skew=(w*w-h*h)*fc*fs/r2;
    const half=max(1,R(scale*r));
    c.fillOval(offset+scale*cx,scale*cy,w*h*scale/r,half,color,skew);
}
function arcEye(x,y,w,color){
    for(let k=-w;k<=w;k++)faceOval(x+k,y+4*k*k/(w*w),1.5,1.6,color);
}
function mouth(x,y,w,m,color){
    const gap=R(w*.145*m);
    faceOval(x,y,w,1+gap,color);
    if(gap>=3)faceOval(x,y+gap*.42,w*.64,gap*.45,0xff8188);
}
// ShapoGFX rows hold a parent, two local keys and the resulting world pose.
function createRig(count){
    const rows=new Float32Array(count*12);
    function key(k,id,parent,x,y,angle=0){
        const row=id*12;
        rows[row]=parent;
        rows[row+1+k*3]=x;
        rows[row+2+k*3]=y;
        rows[row+3+k*3]=angle;
    }
    function pose(t,keys){
        const frame=t*60,base=Math.floor(frame);
        keys(0,base/60);
        keys(1,(base+1)/60);
        c.poseRig(rows.buffer,frame-base);
        return rows;
    }
    return {key,pose};
}
export function beginPose(ctx,t,bias=0){
    scale=ctx.height/154;
    offset=(ctx.width-W*scale)/2;
    yaw=.23*sin(t*1.48)+bias;
    nod=.105*cos(t*2.13);
    roll=.06*sin(t*1.48);
    target(ctx);
}
export function portrait(scene,ctx,t,m){
    beginPose(ctx,t,scene.yawBias);
    if(scene.backdrop)scene.backdrop(ctx,t);
    else{
        if(baseSize!==ctx.height){
            bg.clear(0x091421);
            bg.drawSprite(art.plate,W/2,ctx.height*.5,W*scale,ctx.height);
            baseSize=ctx.height;
        }
        ctx.drawImage(cache,0,0,0,0,ctx.width,ctx.height);
    }
    const blink=scene.blink?scene.blink(t):min(1,max(0,1.36-abs(t%3.17-1.32)/.125));
    scene.draw(t,m,blink);
}
export {scale,offset,headX,headY,roll,yaw,nod,setHead,sprite,joint,ellipse,faceFrame,faceX,faceY,faceSprite,faceOval,arcEye,mouth,createRig};
