import {c,rect,dot,line,pill,oval,text,white,orange,poly,smile,badge} from "../shared/draw.js";
import {yaw,nod,sprite,faceFrame,faceOval,arcEye,createRig} from "../shared/motion.js";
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
// A headband runs behind the fringe. Its ends and the pad centres use the
// same head rotation, including the vertical offset of the nearer ear on nod.
function headband(side){
    for(let pass=0;pass<2;pass++){
        for(let j=0;j<=24;j++){
            const t=j/24, u=side*(39+19*sin(t*PI/2)), z=-3;
            const x=u*cos(yaw)+z*sin(yaw);
            const y=(-42+43*t)*cos(nod)-(z*cos(yaw)-u*sin(yaw))*sin(nod);
            const r=pass?2.2:4.4;
            faceOval(x,y,r,r,pass?(t<.61?0xff8420:0x546299):0x091032);
        }
    }
}
function earcup(side){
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
// Rows are ordered parent first and back to front. Bone 0 is the head;
// the face (7) is the common parent for the eyes and mouth.
const {key,pose}=createRig(15);
function pilotKeys(k,t){
    const breath=1.6*sin(t*2.55),drag=.065*sin(t*1.48-.8);
    const turn=.23*sin(t*1.48)-.115,pitch=.105*cos(t*2.13);
    const sy=sin(turn),cy=cos(turn),sn=sin(pitch),cn=cos(pitch);
    key(k,0,-1,218+3*sin(t*1.48),65+breath,-.095+.075*sin(1.48*t-.3));
    key(k,1,0,-18*sy,-1+18*sn,drag*.42);
    key(k,2,-1,219,109+breath*.45,.01*sin(t*2));
    for(let i=0;i<2;i++){
        const s=i*2-1;
        key(k,3+i,0,0,0);
        const nx=cos(.115)*cy,ny=s*sin(.115)*cn+cos(.115)*sy*sn;
        key(k,5+i,0,s*46*cy-3*sy,4*cn+(3*cy+s*46*sy)*sn,Math.atan2(ny,nx));
        key(k,8+i,7,s*24,8);
        key(k,11+i,0,s*45*cy+14*sy,-12-14*sn,drag+s*.07);
    }
    key(k,7,0,9*sy,5-9*sn);
    key(k,10,7,0,28);
    key(k,13,0,20*sy,-47-20*sn,drag*.28);
    key(k,14,0,16*sy,-43-16*sn,-.025);
}
function pilotParts(t,m,blink){
    const pilotRig=pose(t,pilotKeys);
    for(let n=7;n<pilotRig.length;n+=12){
        const x=pilotRig[n],y=pilotRig[n+1],a=Math.atan2(pilotRig[n+3],pilotRig[n+2]);
        const id=pilotRig[n+4];
        switch(id){
        case 0: break;
        case 1: sprite("back",x,y,149,132,a);break;
        case 2: sprite("jacket",x,y,148,115,a,.5,.07);break;
        case 3: case 4: faceFrame(x,y,a);headband(id===3?-1:1);break;
        case 5: case 6: faceFrame(x,y,a);earcup(id===5?-1:1);break;
        case 7: sprite("skin",x,y,97,108,a);break;
        case 8: case 9:
            if(blink>.87){faceFrame(x,y,a);arcEye(0,0,10,0x161639)}
            else sprite("eye",x,y,id===8?-32:32,26.88*(1-blink),a);
            break;
        case 10: sprite("smile",x,y,14+min(4,m),3+2.25*m,a,.5,.25);break;
        case 11: case 12:{
            const s=id===11?-1:1;
            sprite("lock",x,y,s*24*(1-s*45*sin(yaw)/250),65,a,.48,.12);
            break;
        }
        case 13: sprite("bangs",x,y,129,65,a,.5,.10);break;
        case 14: sprite("goggles",x,y,105,37,a);break;
        }
    }
}

export default {
    id:"B1",asset:"skin",label:"Ready to code?",background:city,fallback:pilot,
    parts:["jacket","back","skin","eye","smile","bangs","goggles","lock"],draw:pilotParts,
    yawBias:-.115,backdrop:skyline,reset:resetSky,
    prepare(set){setConvergence(set.eye,2)}
};
