import {W,c,rect,dot,oval,spark,ink,white,poly,badge} from "../shared/draw.js";
import {ellipse,faceFrame,faceSprite,faceOval,mouth} from "../shared/motion.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;

function pine(x,y,s,col){
    rect(x-1,y-s,3,s,col);
    for(let j=0;j<3;j++)for(let i=0;i<s*.48;i++)
        rect(x-R(i*.48),y-s+j*s*.21+i,2*R(i*.48)+1,1,col);
}
function camp(){
    const sky=0x111437;
    c.clear(sky);badge("C4",0xb9a8ff);
    for(let i=0;i<27;i++)rect(i*61%300,i*37%43,1,1,white);
    for(let x=0;x<W;x++){
        const y=R(32+14*abs(sin(x*.038))+3*sin(x*.2));
        rect(x,y,1,60,0x726ab4);rect(x,y+3+3*sin(x*.13),1,55,0x32367a);
    }
    for(let j=0;j<25;j++)pine(j*13,88,26+j*17%33,0x131a44);
    dot(242,17,12,0xffe899);dot(237,13,11,sky);
    rect(0,81,304,23,0x194146);
    for(let j=0;j<9;j++)pine(j*43,85,40+j*17%26,0x0b1930);
    rect(39,44,9,21,0x733c49);rect(36,42,15,4,0x241831);
    rect(31,61,70,27,0x8d4b47);
    for(let i=0;i<5;i++)rect(31,63+i*5,70,1,0x442039);
    poly(23,37,0x101334,[0,29,32,1,60,1,87,29]);
    poly(29,41,0x663451,[0,22,27,0,53,0,75,22]);
    poly(32,43,0x974c40,[0,22,24,1,47,22]);
    for(let i=0;i<3;i++){
        rect(38+i*22,66,15,17,0x3a233a);
        for(let j=0;j<4;j++)rect(40+i*22+(j%2)*6,68+(j>>1)*7,5,6,0xffc752);
    }
    pine(9,97,75,0x092234);pine(288,96,77,0x0b283a);pine(261,95,54,0x0b283a);
    for(let i=0;i<5;i++)oval(177,94,69-i*10,11-i,0x254445+i*0x101003);
    for(let i=0;i<9;i++)dot(177+34*cos(i*.7),92+6*sin(i*.7),6,0x443953);
}
function fire(t,m){
    for(let i=0;i<8;i++){
        const a=(t*.7+i*.125)%1;
        dot(43+19*a+3*sin(t+a*9),40-38*a,2+3*a,0x544a77);
        dot(176+15*sin(i*4+a*3),58-40*a,1,0xffbc53);
    }
    spark(124,16,3+R(1.5*sin(4*t)),white);spark(219,29,2+R(sin(4*t)),white);
    const x=177+sin(4*t)*2,y=74+2*cos(5*t);
    for(let i=-1;i<=1;i++){
        const u=x+i*14;
        dot(u,y,12,0xff5b21);
        poly(u,y,0xff5b21,[-12,0,3+R(4*sin(t*6+i)),-34+12*abs(i)+R(5*cos(t*6+i)),12,0]);
    }
    dot(x,y,22,0xff952b);dot(x,y+4,17,0xffe95a);
    poly(x,y,0xffe95a,[-16,5,4+R(6*sin(t*6)),-21,14,6]);
    for(let s of [-1,1])oval(x+s*8,y+2,2,t%2.5<.15?1:4,ink);
    oval(x,y+7,3,m,0x741e2c);
    for(let i=0;i<4;i++){dot(148+i*19,98,8,0x302943);oval(148+i*19,95,7,4,0x8278a5)}
}
function fireParts(t,m){
    // The root stays in the stone ring even as the upper flame flickers.
    const a=.064*sin(t*5)+.035*cos(t*8);
    faceFrame(158,102,a,1+2*sin(t*7)/54,1+3*cos(t*6)/61);
    faceSprite("flame",0,0,54,61,.5,.94);
    for(let s=-1;s<=1;s+=2)faceOval(8*s,-19,1.6,3,0x25131b);
    mouth(0,-14,3,m,0x2b1621);
    for(let i=0;i<5;i++){
        const p=(i*.2+t*.67)%1;
        ellipse(158+15*sin(t*2+i*4),56-p*26,1,1,p<.6?0xffed64:0xf87421);
    }
}

export default {
    id:"C4",label:"Waiting for input",background:camp,fallback:fire,
    parts:["flame"],draw:fireParts
};
