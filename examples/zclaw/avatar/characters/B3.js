import {c,rect,dot,line,pill,oval,text,white,smile,badge} from "../shared/draw.js";
import {scale,offset,headX,headY,roll,setHead,sprite,joint,faceFrame,faceX,faceY,faceOval,arcEye} from "../shared/motion.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;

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
function bunnyParts(t,m){
    setHead(94+3*sin(t*1.48),94+2*sin(t*2.5));
    const blue=0x0923e5;
    sprite("shirt",94,147,78,50);
    for(let s=-1;s<=1;s+=2)
        joint("floppy",s*13,-33,-9,-s*82,67,s*(-.49+.14*sin(2.8*t+s)),.86,.56);
    faceFrame(headX,headY,roll);
    faceOval(0,0,54,44,blue);
    faceOval(0,0,49,39,0xffffff);
    for(let s=-1;s<=1;s+=2){
        arcEye(s*19,-6,7,blue);
        for(let j=0;j<2;j++){
            const u=s*(26+5*j);
            line(offset+faceX(u,6)*scale,faceY(u,6)*scale,
                 offset+faceX(u+2,1)*scale,faceY(u+2,1)*scale,blue);
        }
    }
    faceOval(0,7,10,3+m,blue);
}

export default {
    id:"B3",label:"Hello!",background:paper,fallback:bunny,
    parts:["floppy","shirt"],draw:bunnyParts
};
