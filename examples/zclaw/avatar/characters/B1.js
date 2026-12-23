import {c,rect,dot,line,pill,oval,text,white,orange,poly,smile,badge} from "../shared/draw.js";
import {faceOval,faceTrim} from "../shared/motion.js";
import {createPortrait} from "../shared/portrait.js";
import {skyline,resetSky} from "../shared/city.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;

function city(){
    c.clear(0x0a1045);badge("B1",0x60eeff);
    for(let i=0;i<24;i++)rect(11*i,85-6*cos(i),12,28,0x5748bd);
    for(let i=0;i<21;i++){
        const y=86+i*13%14;
        rect(i*10,y,9,30,0x050e29);
        for(let j=0;j<3;j++)rect(i*10+2,y+3+j*5,2,2,j%2?0xffbb84:0x50adff);
    }
    pill(9,25,135,49,9,0x4feaff);pill(11,27,131,45,7,0x0b154b);
    text(23,33,"READY TO",0xf4fdff,2);text(23,51,"CODE?",0xf4fdff,2);
}
function pilot(t,m){
    const x=225+3*sin(t*1.7), y=53+2*cos(t*3),b=0x09133b, blue=0x418bfb,light=0x84dfff;
    // Jacket and earpiece, separate from the head and hair.
    oval(227,121,76,34,b);oval(227,121,69,31,0x4f6bd1);
    rect(206,81,27,23,0xfda28c);poly(219,80,white,[-48,24,-24,3,0,24]);
    poly(219,80,orange,[2,24,28,2,51,24]);
    oval(x,y-3,60,52,b);oval(x,y-3,57,50,blue);
    for(const s of [-1,1]){
        const v=s*roundHair(t,s);
        poly(x,y,b,[s*54,-20,v,28,s*36,41,s*20,16]);
        poly(x,y,light,[s*52,-17,v-4*s,26,s*37,37,s*27,15]);
    }
    oval(x-6,y,41,38,b);oval(x-6,y,39,36,0xffdfcd);
    for(let s of [-1,1]){
        const u=x-10+s*17;
        oval(u,y+15,6,2,0xffaaad);
        if(t%2.5<.16)smile(u,y+4,7,b);
        else{
            oval(u,y+4,8,10,0xffffff);oval(u-2,y+4,6,10,b);
            oval(u-2,y+6,4,6,0x4756be);oval(u-2,y+10,3,2,0x59d0ff);
            dot(u-4,y,2,0xffffff);dot(u+1,y+6,1,0xffffff);
            rect(u-8,y-6,16,3,b);line(u+6,y-5,u+11,y-8,b);
        }
    }
    oval(x-11,y+21,6,2+m,0x8c3048);oval(x-11,y+22+m,4,1,0xff8d94);
    for(let i=0;i<5;i++){
        const u=x-51+i*18;
        poly(u,y,blue,[1,-30,20,-38,24,-14,9,-7+(i%2)*6]);
        poly(u,y,light,[4,-29,16,-35,15,-18,10,-12]);
    }
    poly(x,y,blue,[22,-23,44,-22,39,19,22,33,28,9]);
    pill(x-38,y-49,72,18,8,b);pill(x-34,y-46,29,11,4,0xff761e);pill(x,y-46,29,11,4,0xff761e);
    for(let i=0;i<2;i++)for(let j=0;j<10;j++)rect(x-18+i*34-j,y-46+j,5,1,white);
    dot(x+44,y+2,21,b);dot(x+44,y+2,17,0xff611f);dot(x+44,y+2,13,orange);
    text(x+39,y-4,"Z",white,2);
    line(x+42,y+19,x+24,y+28,b);rect(x+15,y+26,11,5,b);
    for(let i=0;i<3;i++)dot(60+i*11,80,2,i===R(t*4)%3?white:0x55b6ff);
}
function roundHair(t,s){return R(59+5*sin(t*3+s))}
// B1 uses a mirrored eye. Decreasing local X brings both irises towards the nose.
// Row spans inside the eyelids of the 42x34 sprite, starting at row 10.
function setConvergence(buffer,pixels){
    const size=new Uint16Array(buffer,0,2);
    if(size[0]!==42 || size[1]!==34 || pixels===0)return;
    const spans=[15,22, 11,26, 10,28, 9,29, 8,30, 8,30, 8,31, 8,31,
        8,30, 8,30, 8,30, 8,29, 8,29, 9,28, 9,28, 9,27, 10,27, 11,25, 12,24, 13,23];
    const data=new Uint8Array(buffer,4), shift=pixels*42/32;
    // Bake the local gaze pose once at bind time. Keep the lid and coverage fixed.
    for(let i=0;i<spans.length;i+=2){
        const row=(10+i/2)*42, right=spans[i+1];
        for(let x=spans[i];x<right;x++){
            const u=min(right,x+shift), lo=Math.floor(u), f=u-lo;
            const dst=4*(row+x), a=4*(row+lo), b=4*(row+min(right,lo+1));
            for(let k=0;k<3;k++)
                data[dst+k]=min(data[dst+3],R(data[a+k]*(1-f)+data[b+k]*f));
        }
    }
}
// The foreground lock crosses the temple under the fringe. Fade its root
// towards the underlying hair, including the ink on the two overlapping
// edges. Keep the face edge, outer silhouette and pointed ends intact.
function bindHair(set){
    const lock=new Uint8Array(set.lock,4),temple=new Uint8Array(set.temple,4);
    if(lock.length!==49*83*4||temple.length!==32*88*4)return;
    for(let y=0;y<27;y++){
        const t=min(1,max(0,(y-5)/22)),weight=t*t*(3-2*t);
        for(let x=0;x<49;x++){
            const p=(y*49+x)*4;
            for(let k=0;k<4;k++)lock[p+k]=R(lock[p+k]*weight);
        }
    }
    for(let y=0;y<49;y++){
        for(let x=0;x<16;x++){
            const p=(y*32+x)*4;
            const coverage=max(0,min(1,(x-5)/9))+max(0,(y-32)/17);
            if(coverage>=1)continue;
            // Keep coverage over skin. Grade the inward seam into the
            // same blue as the lock instead of punching through to skin.
            const f=(1-coverage)*temple[p+3]/255;
            temple[p]=R(temple[p]*coverage+247*f);
            temple[p+1]=R(temple[p+1]*coverage+156*f);
            temple[p+2]=R(temple[p+2]*coverage+82*f);
        }
    }
    // Where the fringe sits over the temple, carry the strand shadow
    // across the root. Stop before the outward point at either temple.
    const fringe=new Uint8Array(set.bangs,4);
    if(fringe.length!==168*113*4)return;
    for(let y=22;y<53;y++)for(let i=0;i<2;i++){
        const t=max(0,1-((y-38)/15)**2);
        for(let j=0;j<41;j++){
            const p=4*(168*y+(i?167-j:j)),alpha=fringe[p+3];
            if(alpha<32)continue;
            const f=t*max(0,1-fringe[p]*2/alpha);
            fringe[p]=R(fringe[p]*(1-f)+.94*alpha*f);
            fringe[p+1]=R(fringe[p+1]*(1-f)+.54*alpha*f);
            fringe[p+2]=R(fringe[p+2]*(1-f)+.29*alpha*f);
        }
    }
}
// A headband runs behind the fringe. Its ends and the pad centres use the
// same head rotation, including the vertical offset of the nearer ear on nod.
function headband(side,yaw,nod){
    // The arch curves from behind the crown to the ear plane.
    const u=sin(yaw),v=cos(yaw)*sin(nod),a=side*cos(yaw),b=side*u*sin(nod),h=cos(nod);
    faceTrim(39*a-12*u,39*b-50*h+12*v,60*a-9*u,60*b-28*h+9*v,
        58*a,58*b-3*h,.62,9,5,0x091032,0x303d78,0x96b4da);
}
function earcup(side,yaw,nod){
    // The outer normal tilts down slightly. Its projected length controls
    // thickness, its dot product with the camera controls end-cap visibility.
    const tilt=.115, ct=cos(tilt),st=sin(tilt);
    const nx=side*ct*cos(yaw);
    const ny=st*cos(nod)+side*ct*sin(yaw)*sin(nod);
    const nz=st*sin(nod)-side*ct*sin(yaw)*cos(nod);
    const length=sqrt(nx*nx+ny*ny);
    const ink=0x080f30, rim=abs(nz)*17;
    // Rounded stacked sections, drawn back to front along the cup axis.
    for(let pass=0;pass<2;pass++)for(let j=0;j<=18;j++){
        const i=nz>=0?j:18-j;
        const r=i<=7?18-0.31*(i-4)**2:17-0.105*(i-12)**2;
        const color=i===0||i===7||i===18?ink:i<7?0x233066:
            i===8?0xffcc71:i<14?0xff7816:0xd8450e;
        if(pass===0)faceOval(side*i*length,0,rim+2,r+1,ink);
        else faceOval(side*i*length,0,rim+1,r-1,color);
    }
    // The far side only exposes its cushion. The logo stays on the outside.
    if(nz>0){
        const u=side*18*length;
        faceOval(u,0,rim+1,14,ink);
        faceOval(u,0,rim,12,0xff791c);
        if(rim>2.8){
            const mark=rim<4?0xffbd72:white;
            faceOval(u,-5,rim*.65,1,mark);
            faceOval(u,5,rim*.65,1,mark);
            for(let j=-5;j<=5;j++)faceOval(u-j*2*nz,j,1,1,mark);
        }
    }
    faceOval(side*11*length,-9,1.8,3,0xffce77);
}
// Head origin between the ears. Positive Z points towards the camera.
const portrait=createPortrait({
    motion(p,t){
        p.yaw=.445*sin(t*1.48);
        p.pitch=.165*cos(t*2.13);
        p.roll=.22*sin(1.48*t-.3);
        p.breath=1.6*sin(t*2.55);
        p.x=218+3*sin(t*1.48);
        p.y=73+p.breath;
        p.swing=.065*sin(t*1.48-.8);
    },
    contour:{radius:60,depth:36,cols:16,profile:[1,1,1,1,.97,.72,.12]},
    layers:[
        {asset:"back",y:-9,z:-15,w:149,h:132,swing:.42},
        {asset:"jacket",parent:"world",x:219,y:109,w:148,h:115,ay:.07,
            lift:p=>p.breath*.45,rotate:(_,t)=>.01*sin(t*2),
            neck:{x:1.4,y:13,outer:21,inner:16,ink:0x080e31,fill:0xfba398}},
        {pair:true,paint:headband},
        {name:"ear",pair:true,x:46,paint:earcup,rotate:(p,t,s)=>{
            const nx=cos(.115)*cos(p.yaw),ny=s*sin(.115)*cos(p.pitch)+cos(.115)*sin(p.yaw)*sin(p.pitch);
            return Math.atan2(ny,nx);
        }},
        {kind:"skin",asset:"skin",y:-3,z:32,w:97,h:108},
        {kind:"eye",asset:"eye",parent:"face",pair:true,x:24,y:8,w:32,h:26.88,
            radius:14,rise:4,close:.87,lid:10},
        {kind:"mouth",asset:"smile",parent:"face",y:28,w:14,h:3,ay:.25,widen:4,open:2.25},
        {asset:"lock",pair:true,x:45,y:-20,z:23,w:24,h:62,ax:.58,ay:.12,
            swing:.24,angle:.04,perspective:250,
            temple:{asset:"temple",anchor:"ear",x:-3,y:-5,w:25,h:74,rate:66}},
        {asset:"bangs",parent:"face",y:-52,w:129,h:65,ay:.10,swing:.12,curve:[78,37,16]},
        {asset:"goggles",y:-51,z:46,w:105,h:37,angle:-.025,curve:[84,68,12]}
    ]
});

export default {
    id:"B1",asset:"skin",label:"Ready to code?",background:city,fallback:pilot,
    ...portrait,
    backdrop:skyline,reset:resetSky,
    prepare(set){setConvergence(set.eye,2);bindHair(set)}
};
