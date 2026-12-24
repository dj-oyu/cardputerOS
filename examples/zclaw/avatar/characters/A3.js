import {c,rect,dot,pill,oval,spark,text,white,smile,badge} from "../shared/draw.js";
import {scale,offset,headX,headY,roll,setHead,joint,faceFrame,faceSprite,faceOval,arcEye,mouth} from "../shared/motion.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;

function space(){
    c.clear(0x181338);badge("A3",0xe0b6ff);text(34,8,"ZCLAW",white);
    for(let i=0;i<28;i++)rect(i*83%302,17+i*41%81,1,1,0x897ac8);
    for(let s=0;s<2;s++)for(let i=0;i<5;i++)
        dot(s?304-i*13:i*13,99+4*i,24-i*2,i%2?0x543282:0x392768);
    text(126,92,"LISTENING",0xf5deff);
}
function jelly(t,m){
    const x=152+3*sin(t*2),y=40+4*sin(t*3);
    for(let s of [-1,1])for(let i=0;i<10;i++){
        const h=R(3+(8+8*sin(i*.91+t*5))*abs(cos(i*.45+t*2)));
        pill(150+s*(58+9*i),50-h,5,2*h,2,i%3?0xd19bff:0xffdaff);
    }
    for(let i=-3;i<=3;i++)for(let j=0;j<15;j++)
        dot(x+i*9+(3+j*.18)*sin(t*4+i+j*.37),y+10+j*2,3,i%2?0xa983ed:0x99e8ff);
    oval(x,y,39,27,0xf3dfff);oval(x,y,37,25,0xbb92ef);
    oval(x,y-4,33,20,0xcfaaff);
    for(let i=-3;i<=3;i++)dot(x+10*i,y+12+2*sin(i+t*4),7,0xdcb6ff);
    oval(x-17,y-17,6,3,white);dot(x-8,y-20,2,white);
    for(const s of [-1,1]){
        smile(x+s*14,y-4,6,0x211846);oval(x+s*22,y+5,4,2,0xffb5dc);
        spark(x+s*55,y-22+6*s,3+R(sin(t*4+s)),white);
    }
    oval(x,y+5,5,2+m,0x392056);oval(x,y+6+m,3,1,0xff97bd);
}
function jellyParts(t,m){
    setHead(152+5*sin(t*1.48),57+4*sin(t*2.35),.05*sin(t*1.48));
    for(let i=0;i<6;i++){
        const x=(i-2.5)*13, z=i%2?-7:6;
        joint("tentacle",x,12,z,i%2?14:-16,41+4*cos(i*2),
            .19*sin(3.2*t+i*.68)-x*.008,.5,.08);
    }
    faceFrame(headX,headY,roll,1+2*cos(2.35*t)/103);
    faceSprite("dome",0,0,103,63);
    for(let s=-1;s<=1;s+=2){
        arcEye(s*19,4,6,0x231841);
        faceOval(s*26,13,5,2,0xffbada);
        for(let i=0;i<10;i++){
            const h=(4+7*abs(sin(t*5+i*.6))+m*2)*(.25+.75*sin(i*PI/10));
            const px=offset+scale*(152+s*(62+i*7));
            pill(px-1,scale*(67-h),3,scale*2*h,1,0xe3baff);
        }
    }
    mouth(0,12,6,m,0x321941);
}

export default {
    id:"A3",label:"Listening...",background:space,fallback:jelly,
    parts:["dome","tentacle"],draw:jellyParts
};
