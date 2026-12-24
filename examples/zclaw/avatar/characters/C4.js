import {period} from "../shared/city.js";
import {randomBelow} from "../shared/clouds.js";
import {W,c,cache,bg,mixRGB,rect,dot,oval,spark,ink,white,poly,badge} from "../shared/draw.js";
import {art,scale,offset,createRig,ellipse,faceFrame,faceSprite,faceOval,faceStroke,mouth} from "../shared/motion.js";
const {sin,cos,round:R,abs,max}=Math;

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

let expression="calm",cachedHeight=0,cachedLight=-1;
const skyTop=[0x7ab5e6,0x307dd3,0x803b82],skyEdge=[0xf7e8cf,0xb5eaf9,0xff9c61];
const sunY=[20,9,25],wash=[0xb7e7ff,0x76cbed,0xf97747],strength=[79,57,45];
const embers=new Uint8Array(18);
function lightCamp(){
    for(let i=0;i<embers.length;i++)embers[i]=randomBelow(96);
    if(period===3)return;
    // Reuse the mountain silhouettes, replacing only the strip of night sky.
    const tint=wash[period],alpha=strength[period];
    bg.fillTriangle(0,0,W,0,W,108,tint,alpha);
    bg.fillTriangle(0,0,W,108,0,108,tint,alpha);
    for(let y=0;y<20;y++)bg.fillRect(0,y,W,1,mixRGB(skyTop[period],skyEdge[period],y/19));
    // The valley under the old crescent extends lower than the other ridges.
    bg.fillTriangle(196,20,286,20,242,39,skyEdge[period],255);
    bg.fillCircle(245,sunY[period],period===2?10:7,period===2?0xffeb98:0xfff9cd);
    if(period===2)bg.fillRect(235,31,20,2,0xffb674);
    if(period===0){
        for(let i=0;i<3;i++){
            const x=134+i*14,y=10+(embers[i]%9);
            bg.drawLine(x-3,y-2,x,y,0x445474);bg.drawLine(x,y,x+3,y-2,0x445474);
        }
    }
}
const root=createRig(1);
function flameKey(k,t){
    const lean=expression==="curious"||expression==="wink"?.17:
        expression==="puzzled"?-.16:expression==="think"?.09*sin(t*2.5):0;
    root.key(k,0,-1,158,102,lean+.048*sin(t*5)+.021*cos(t*8));
}

// The bottom of the 154px study contains a baked English caption. In chat,
// retain only the landscape above it, including the hearth and the cabin.
function backdrop(ctx){
    if(cachedHeight!==ctx.height||cachedLight!==period){
        cachedLight=period;
        cachedHeight=ctx.height;
        const height=ctx.height===108?142:ctx.height;
        bg.clear(0x101337);
        bg.drawSprite(art.C4,W/2,height/2,ctx.height===108?W:W*scale,height,0);
        if(ctx.height===108){bg.fillRect(4,1,33,19,0x101337);lightCamp()}
    }
    ctx.drawImage(cache,0,0,0,0,W,ctx.height);
}
function fireParts(t,m,blink){
    const chat=c.height===108;
    const size=chat?142/154:scale;
    const e=expression,happy=e==="happy"||e==="laugh",worry=e==="worry"||e==="puzzled";
    const shock=e==="shock",thinking=e==="think",focus=e==="focus";
    const pose=root.pose(t,flameKey);
    const x=chat?(pose[7]-offset)/scale:pose[7],y=pose[8]*size/scale;
    const flameScale=size/scale,heat=happy||shock?1.08:worry?.94:1;
    // The root stays inside the stone ring and the face shares the flame pivot.
    faceFrame(x,y,Math.atan2(pose[10],pose[9]),flameScale*(1+.035*sin(t*7)),
        flameScale*(heat+.042*cos(t*6)));
    faceSprite("flame",0,0,54,61,.5,.94);
    const ink=0x361220;
    for(let s=-1;s<=1;s+=2){
        const u=8*s;
        if(happy || (e==="wink"&&s<0)){
            faceStroke(u-3,-18,u,-24,u+3,-18,2,ink);
        }else{
            const r=shock?4:e==="deadpan"||e==="smug"?1:3;
            faceOval(u+(thinking?1.4:0),thinking?-21:-19,shock?2.5:1.7,max(.7,r*(1-blink)),ink);
            if(focus||worry||e==="curious"){
                const slope=focus?2:worry?-2:0;
                faceStroke(u-3*s,-24+slope,u,-24,u+3*s,-24-slope,1.5,ink);
            }
        }
        if(happy||e==="wink")faceOval(12*s,-15,2,1,0xff8042);
    }
    if(worry&&!m)faceStroke(-3,-12,0,-16,3,-12,1.8,ink);
    else if((happy||e==="smug"||e==="wink")&&!m&&e!=="laugh")
        faceStroke(-4,-15,0,-10,4,-15,2,ink);
    else mouth(0,-13,shock?3:e==="laugh"?5:3,max(m,shock?5:e==="laugh"?4:0),ink);
    // Each ember follows a stable path. Quiet the hearth while pondering.
    for(let i=0;i<(thinking?2:6);i++){
        const p=(embers[i]/96+t*(.26+embers[i+6]/300))%1;
        const drift=(embers[i+12]-48)*.3;
        ellipse(x+flameScale*(drift+3*sin(t*2+i*4)+p*6),
            y-flameScale*(42+p*(20+embers[i]/5)),1,1,p<.55?0xffed64:0xff7421);
    }
    if(chat&&period===3){
        const glint=sin(t*5)+.45*cos(t*8);
        rect(144,98,5,1,glint>0?0xffb453:0xce7a36);
        rect(170,97,4,1,glint>.55?0xffcd75:0xd98848);
    }
}

export default {
    id:"C4",name:"焚き火",asset:"flame",homeX:192,restMouth:0,
    label:"Waiting for input",background:camp,fallback:fire,
    parts:["C4","flame"],backdrop,draw:fireParts,
    reset(){cachedHeight=0;expression="calm"},
    setExpression(key){expression=key}
};
