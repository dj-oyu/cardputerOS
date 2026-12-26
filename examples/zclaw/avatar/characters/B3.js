import {c,bg,cache,rect,dot,line,pill,oval,text,smile,badge} from "../shared/draw.js";
import {decodeMotion} from "../shared/b3-motion.js";
import {readFileSync} from "node:fs";
import {period} from "../shared/city.js";
const {sin,cos,min,max,PI}=Math;
const blue=0x0825bd;
const white=0xffffff;
let expression="calm";
function paper(){
    c.clear(0xfffdf8);
    text(159,25,"HELLO!",0x143afa,3);
    dot(214,78,20,0x143afa);pill(210,65,9,15,4,white);
    for(let i=0;i<3;i++)rect(211+i*3,83,2,2,white);
    rect(214,80,1,6,white);rect(210,86,9,2,white);
    for(let j=0;j<2;j++)for(let i=0;i<22;i++)rect(269+14*j+i,i,7,1,0x144af8);
}
function bunny(t,m){
    const x=77,y=66+3*cos(t*4),blue=0x103bf4;
    for(let s of [-1,1]){
        for(let i=0;i<=16;i++)dot(x+s*(7+2.8*i),y-25-23*sin(i*.14)+i*.35*sin(t*4+s),4+i*.35,blue);
        for(let i=0;i<2;i++)for(let j=-10;j<=10;j++)
            dot(214+s*(27+i*10+4*sin(5*t)-.034*j*j),78+j,1,blue);
    }
    oval(x,y,43,31,blue);oval(x,y,39,27,0xffffff);
    for(let s of [-1,1]){
        smile(x+s*16,y-4,6,blue);
        for(let i=0;i<2;i++)line(x+26*s+i*3,y+3,x+26*s+i*3-2,y+8,blue);
    }
    oval(x,y+9,6,3+m,blue);rect(x-15,y+28,30,14,blue);text(x-2,y+30,"Z",white);
    badge("B3",blue,white);
}

// Two spot inks on tinted paper. Leave the clock and caption clear.
const paperTints=[0xe3f6ff,0xdaf4ff,0xffebd4,0xc6d4fc];
let printed=-1;
function printDots(ctx){
    ctx.clear(paperTints[period]);
    for(let y=0;y<108;y+=5){
        const left=54-y*.55,right=158+y*.6;
        for(let x=(y%2)*5;x<304;x+=10){
            if(x<left || x>right && (x<190 || y<26 || y>86))
                ctx.fillOval(x,y,0.8,0.8,blue);
        }
    }
}
function chatBackdrop(ctx){
    if(printed!==period){printDots(bg);printed=period}
    ctx.drawImage(cache,0,0,0,0,ctx.width,ctx.height);
}

// Pack order follows portrait.py. The expression is the only user-facing cue.
const ids=["A12","A09","A03","A11","A02","A02B","A05","A06","A07"];
const cues={calm:1,curious:4,think:0,puzzled:7,happy:8,laugh:2,smug:3,
    wink:5,focus:6,shock:1,worry:1,deadpan:1};
let clips,epoch=-1,action=1;
function load(){
    const bytes=readFileSync("/sd/layers/b3.rig"),list=[];
    let i=0;
    for(let n=0;n<ids.length;n++){
        const len=bytes[i]+256*bytes[i+1];
        i+=2;
        const clip=decodeMotion(bytes.subarray(i,i+len));
        if(!clip.headParts)throw Error("Expected B3R5");
        list.push(clip);
        i+=len;
    }
    if(i!==bytes.length)throw Error("Bad B3 motion pack");
    return list;
}
let rows,s,ox,oy,x,y,u,v;
function X(j){return ox+s*rows[12*j+7]}
function Y(j){return oy+s*rows[12*j+8]}
function bind(j){
    x=X(j);y=Y(j);u=s*rows[j*12+9];v=s*rows[j*12+10];
}
// Keep the open mouth rounded even at a projected radius of two pixels.
function openMouth(a,b,m){
    const p=layers[100],stretch=1+.4*m;
    c.drawSprite(p.data,x+u*(a+p.a)-v*(b+p.b*stretch),y+v*(a+p.a)+u*(b+p.b*stretch),
        p.w*s,p.h*s*stretch,Math.atan2(v,u));
}
function curve(a,b,d,e,f,g,w,color){
    c.strokeQuad(x+u*a-v*b,y+v*a+u*b,x+u*d-v*e,y+v*d+u*e,x+u*f-v*g,y+v*f+u*g,s*w,color);
}
function bar(a,b,d,e,w,color){
    c.strokeQuad(a,b,(a+d)*.5,(b+e)*.5,d,e,w*s,color);
}

const views=[0,10,13,15,17,19,21,23,26,32];
let layers,gaze,handCues;
function loadParts(){
    const bytes=readFileSync("/sd/layers/b3.parts");
    const data=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
    let at=0;
    const list=[],eyes=[];
    for(let i=0;i<58+2*(views.length-1)+24+1;i++){
        const a=data.getInt16(at,true)/2,b=data.getInt16(at+2,true)/2;
        const w=data.getUint16(at+4,true),h=data.getUint16(at+6,true);
        const end=at+8+4*w*h;
        if(!w||!h||end>bytes.length)throw Error("Bad B3 part");
        list.push({a,b,w:w*3,h:h*3,data:bytes.buffer.slice(bytes.byteOffset+at+4,bytes.byteOffset+end)});
        at=end;
        if(i>=3&&i<=21&&i%2){
            for(let j=0;j<4;j++,at+=2)eyes.push(data.getInt16(at,true)/16);
        }
    }
    if(at+2*96*(ids.length-4)!==bytes.length)throw Error("Invalid B3 art");
    handCues=new Uint8Array(bytes.buffer.slice(bytes.byteOffset+at,bytes.byteOffset+bytes.length));
    layers=list;gaze=eyes;
}
function stamp(index,scale=1){
    const p=layers[index];
    c.drawSprite(p.data,x+scale*(u*p.a-v*p.b),y+scale*(v*p.a+u*p.b),
        p.w*s*scale,p.h*s*scale,Math.atan2(v,u));
}
function feature(index,a,b,scale=1){
    const cx=x,cy=y;
    x+=a*u-b*v;y+=a*v+b*u;
    stamp(index,scale);
    x=cx;y=cy;
}
function viewIndex(frame){
    let n=0;
    while(n+1<views.length && frame*2>=views[n]+views[n+1])n++;
    return n;
}
function face(head,yaw,m,blink,t,n){
    for(let j=0;j<2;j++){
        bind(8);
        const a=(j?37:-86)+yaw*14,b=j?-190:-163;
        x+=u*a-v*b;y+=v*a+u*b;
        u=s*(j?head.rightU:head.leftU);v=s*(j?head.rightV:head.leftV);
        x+=yaw*(24*u-8*v);y+=yaw*(24*v+8*u);
        stamp(j);
    }
    bind(8);
    stamp(2+2*n);
    x=ox+head.glassesX*s;y=oy+head.glassesY*s;
    stamp(3+2*n);
    bind(8);
    const k=expression;
    for(let j=0;j<2;j++){
        const idx=4*n+2*j;
        const neutral=action!==0&&action!==3;
        const q=neutral?(j?55:-54)+2*sin(t*1.7):gaze[idx];
        const z=neutral?(j?-101:-85):gaze[idx+1];
        if(blink>.8||k==="deadpan")curve(q-14,z,q,z,q+14,z,7,blue);
        else if(k==="happy"||k==="laugh"||(!j&&k==="wink"))curve(q-16,z+6,q,z-18,q+16,z+6,7,blue);
        else feature(54,q,z,k==="shock"?.65:1-.14*yaw);
    }
    const a=9+90*yaw,b=-62-25*yaw;
    feature(55,a,b);
    if(k==="worry"||k==="puzzled")curve(a-12,b+47,a,b+28,a+12,b+47,6,blue);
    else if(k==="smug"||k==="wink"||k==="happy")curve(a-13,b+36,a,b+54,a+13,b+34,6,blue);
    else if(m||k==="shock"||k==="laugh")openMouth(a+4,b+41,m);
    else feature(56,a+4,b+41);
    curve(-94+53*yaw,-158-1*yaw,-83+52*yaw,-176-8*yaw,-61+51*yaw,-175-10*yaw,6,blue);
    curve(6+21*yaw,-175-17*yaw,19+15*yaw,-187-21*yaw,33+19*yaw,-177-29*yaw,6,blue);
}
// Mesh columns 1 and 4 are pinned to the shoulder and elbow. Keep the
// rounded ends at their rest width even as the arm points at the camera.
const armGrid=new Int16Array(6*2*2);
function upper(j){
    const p=layers[57],ax=X(j),ay=Y(j),dx=X(j+2)-ax,dy=Y(j+2)-ay;
    const length=Math.sqrt(dx*dx+dy*dy);
    const ux=length>0?dx/length:0,uy=length>0?dy/length:1;
    const cap=s*p.w/5,half=s*p.h/2;
    for(let i=0;i<=5;i++){
        const along=i===0?-cap:i===5?length+cap:(i-1)*length/3;
        const cx=ax+ux*along,cy=ay+uy*along;
        armGrid[2*i]=Math.round(16*(cx+uy*half));
        armGrid[2*i+1]=Math.round(16*(cy-ux*half));
        armGrid[12+2*i]=Math.round(16*(cx-uy*half));
        armGrid[13+2*i]=Math.round(16*(cy+ux*half));
    }
    c.drawSpriteMesh(p.data,armGrid.buffer,5,1);
}
function lower(j,frame,yaw,grip=0){
    const a=X(2+j),b=Y(2+j);
    bind(4+j);
    bar(a,b,x,y,54,blue);
    // The forearm outline covers the upper arm at the elbow in every
    // clip. Bridge its 27-unit cap into the exposed 48% of the mesh,
    // stopping at the cuff even when perspective shortens the bone.
    const dx=X(j)-a,dy=Y(j)-b;
    const length=Math.sqrt(dx*dx+dy*dy)/s;
    const exposed=.48*length;
    if(exposed>27){
        const radius=min(20,exposed-9);
        const reach=(exposed-radius)/length;
        bar(a,b,a+dx*reach,b+dy*reach,2*radius,white);
    }
    let index=22+j+(yaw>.7?2:0);
    if(action===2){index=34+2*(Math.round(frame/3)%8)+j;u=s;v=0}
    if(!j&&action===0&&frame>=7)index=26+min(7,Math.round((frame-8)/2));
    if(grip)index=grip&127;
    stamp(index,action===2||index>=76?1:.96);
    bar(a,b,x,y,36,white);
}
// Project the editable shirt across ribs, lumbar joint and pelvis.
const grid=new Int16Array(9*3*2);
function torso(yaw){
    const p=layers[50];
    for(let i=0;i<=8;i++){
        const dy=p.b+(i/8-.5)*p.h;
        const f=dy<592?max(0,(dy-478)/114):min(2,1+(dy-592)/72);
        const lo=f<1?11:10,hi=lo-1,t=f<1?f:f-1;
        const cy=lo===11?478+t*114:592+t*72;
        const cx=lo===11?196+7*t:203;
        const k=lo*12+9;
        const r=s*(rows[k]*(1-t)+rows[k-12]*t),q=s*(rows[k+1]*(1-t)+rows[k-11]*t);
        // A12: the placket turns farther than the silhouette. The far
        // sleeve stays behind the chest as the side seam rolls across it.
        const turn=action===0?yaw:0;
        const chest=max(0,1-Math.abs(dy-500)/170);
        for(let j=0;j<3;j++){
            const shift=j===1?35+7*chest:j===2?25*chest:12;
            const a=(p.a+(j-1)*p.w*.5-cx)*(1-.15*yaw)+turn*shift;
            // The art study extends the skirt past the portrait crop.
            const b=dy-cy+max(0,dy-690)*1.8;
            grid[6*i+2*j]=Math.round(16*(X(lo)*(1-t)+X(hi)*t+r*a-q*b));
            grid[6*i+2*j+1]=Math.round(16*(Y(lo)*(1-t)+Y(hi)*t+q*a+r*b));
        }
    }
    c.drawSpriteMesh(p.data,grid.buffer,2,8);
}
function collar(yaw,n){
    if(action===0&&n){
        const far=58+2*(n-1);
        bind(7);stamp(far);
        bind(6);stamp(far+1);
        return;
    }
    bind(6);
    x=(x+X(7))*.5;y=(y+Y(7))*.5;
    stamp(53);
    bind(7);stamp(52,1-yaw*.23);
    bind(6);stamp(51);
}
function prepare(){
    if(!clips)clips=load();
    if(!layers)loadParts();
}
function draw(t,m,blink){
    if(epoch<0)epoch=t;
    const elapsed=max(0,t-epoch),clip=clips[action],duration=clip.frames/clip.fps;
    const time=action===0?min(elapsed,max(0,2*duration-elapsed)):elapsed%duration;
    const turn=action===0?min(1,max(0,(time*24-4)/26)):0;
    const yaw=action===3?1:turn*turn*turn*(10-15*turn+6*turn*turn);
    rows=clip.pose(c,time);
    const frame=time*24,large=c.height>108;
    // Frame the longer takes to include the wrist and hip extrema.
    const scale=action<2?.8:action===3||action===6||action===8?.704:.76;
    const zoom=(large?1.39:1)*108/(action===0?365:action===1?475:action===2?428:action===3?504:action===7?552:510);
    s=scale*zoom;
    ox=98+zoom*((action===3?-44:0)+240-195*scale-(action===0||action===1?247:242));
    oy=zoom*((action<2?49:action===8?81:51)-(action===0?125:action===1?48:action===2?95:action===3?118:66));
    bar(X(8),Y(8)-4*s,(X(6)+X(7))*.5,(Y(6)+Y(7))*.5,54,blue);
    const view=viewIndex(action===0?frame:action===3?32:0);
    if(action>=4){
        const at=2*((action-4)*96+Math.floor(frame));
        const near=handCues[at],far=handCues[at+1];
        upper(1);
        if(far&128)lower(1,frame,yaw,far);
        if(near&128){upper(0);lower(0,frame,yaw,near)}
        torso(yaw);
        if(!(near&128))upper(0);
        collar(yaw,view);
        if(action===5)lower(1,frame,yaw,far); // A02B rests this hand on the hip
        face(clip.headParts(),yaw,m,blink,t,view);
        if(!(far&128)&&action!==5)lower(1,frame,yaw,far);
        if(!(near&128))lower(0,frame,yaw,near);
        return;
    }
    upper(1);
    if(action===3||action===0)lower(1,frame,yaw);
    if(action===3)upper(0);
    torso(yaw);
    if(action!==3)upper(0);
    collar(yaw,view);
    if(action===1)lower(1,frame,yaw);
    face(clip.headParts(),yaw,m,blink,t,view);
    if(action===2)lower(1,frame,yaw);
    lower(0,frame,yaw);
}
export default {
    id:"B3",label:"Hello!",background:paper,fallback:bunny,
    homeX:192,clockX:180,reset(){printed=-1;epoch=-1},parts:[],prepare,backdrop:chatBackdrop,chatBackdrop,draw,
    setExpression(key){
        expression=key;
        const next=cues[key]??1;
        if(next!==action){action=next;epoch=-1}
    },
    get motionId(){return ids[action]}
};
