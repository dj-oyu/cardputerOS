import {H,c,rect,dot,line,oval,text,white,orange,badge} from "../shared/draw.js";
import {scale,offset,roll,yaw,nod,faceFrame,faceOval} from "../shared/motion.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;

function crt(){
    c.clear(0x140707);badge("C1",orange);text(35,8,"ZCLAW",white);text(231,8,">>> TALKING",orange);
}
function face(t,m){
    const gaze=R(5*sin(2*t)), open=t%2.7>.15;
    for(let s of [-1,1]){
        const x=152+62*s;
        for(let i=-17;i<=17;i++)dot(x+i,23+2*sin(t*4+s)+i*i*.021,2,orange);
        if(open){
            oval(x,54,31,22,0xb9451d);oval(x,54,29,20,0xffefc9);
            oval(x+gaze-7*s,54,17,19,0x260c0a);
            dot(x+gaze-7*s-6,46,5,white);dot(x+gaze-7*s+4,62,2,orange);
        }else rect(x-25,53,50,4,orange);
        for(let i=0;i<3;i++)for(let j=0;j<8;j++)rect(x+27*s+i*7-j,77+j,4,1,orange);
    }
    oval(152,81,18,5+2*m,orange);oval(152,80,16,4+2*m,0x361013);
    oval(152,83+m,11,2+m,0xff6748);
    for(let y=19;y<H;y+=4)line(0,y,303,y,0x39120e);
}
function crtParts(t,m,blink){
    faceFrame(152+15*sin(yaw),82-21*sin(nod),roll);
    const x=0,y=0,amber=0xff9641;
    for(let s=-1;s<=1;s+=2){
        const u=x+61*s,v=y,h=R(29*(1-blink));
        for(let k=-20;k<=20;k++)faceOval(u+k,v-43+2*sin(3*t+s)+k*k*.022,2,2,amber);
        faceOval(u,v,32,h+2,amber);
        if(h>2){
            faceOval(u,v,31,h,0xfff4da);
            const gaze=u+24*sin(yaw)-s*7;
            faceOval(gaze,v,18,h*.92,0x241013);
            if(h>14)faceOval(gaze-5,v-h*.38,5,5,white);
        }
        for(let j=0;j<3;j++)for(let k=0;k<10;k++)faceOval(u+s*(24+j*10)-k,v+28+k,2,1,amber);
    }
    const gape=3+m*2;
    faceOval(x,y+43,20,gape+2,amber);faceOval(x,y+43,18,gape,0x371111);
    faceOval(x,y+43+gape*.45,12,gape*.47,0xff6748);
    for(let j=27;j<150;j+=4)line(offset,j*scale,offset+304*scale-1,j*scale,0x43170d);
}

export default {
    id:"C1",label:"Talking...",background:crt,fallback:face,
    parts:[],draw:crtParts
};
