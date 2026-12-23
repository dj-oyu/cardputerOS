import {readFileSync,existsSync} from "node:fs";
import {c,target,cache,bg,W,oval} from "./draw.js";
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
    if(!existsSync(root+(plate||scene.asset)+".spr"))return;
    const set=plate?{plate:readLayer(root+plate+".spr")}:{};
    for(const key of scene.parts)set[key]=readLayer(root+key+".spr");
    if(scene.prepare)scene.prepare(set);
    if(scene.reset)scene.reset(scene);
    art=set;
}
function setHead(x,y,angle=roll){
    headX=x;headY=y;roll=angle;
}
function sprite(key,x,y,w,h,angle=0,ax=.5,ay=.5){
    const dx=(.5-ax)*w,dy=(.5-ay)*h;
    c.drawSprite(art[key],offset+scale*(x+dx*cos(angle)-dy*sin(angle)),
        scale*(y+dx*sin(angle)+dy*cos(angle)),w*scale,h*scale,angle);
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
function faceSprite(key,x,y,w,h,ax=.5,ay=.5){
    sprite(key,faceX(x,y),faceY(x,y),fw*w,fh*h,fa,ax,ay);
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
    const blink=min(1,max(0,1.36-abs(t%3.17-1.32)/.125));
    scene.draw(t,m,blink);
}
export {scale,offset,headX,headY,roll,yaw,nod,setHead,sprite,joint,ellipse,faceFrame,faceX,faceY,faceSprite,faceOval,arcEye,mouth,createRig};
