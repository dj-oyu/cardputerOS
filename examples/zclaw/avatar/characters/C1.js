import {H,c,rect,dot,line,oval,text,white,orange,badge} from "../shared/draw.js";
import {beginPose,faceOval,faceStroke,faceShape,faceX,faceY,offset,scale} from "../shared/motion.js";
import {createPortrait} from "../shared/portrait.js";
import {period} from "../shared/city.js";
import {randomBelow} from "../shared/clouds.js";
const {sin,cos,abs,round:R,max,min}=Math;
const amber=0xff9641,cream=0xfff4da;
const pupil=[-.52,-1,.52,-1,.79,-.9,.95,-.62,1,-.28,1,.28,.95,.62,.79,.9,
    .52,1,-.52,1,-.79,.9,-.95,.62,-1,.28,-1,-.28,-.95,-.62,-.79,-.9];
const glass=[0x19131b,0x221513,0x230d08,0x100608];
const glint=[0x413648,0x583c30,0x673118,0x240e0a];
const phosphor=[0x542318,0x502214,0x682110,0x87320e];
let expression="calm",compact=false,look=0,returnAt=-1;
function crt(){
    c.clear(0x140707);badge("C1",orange);text(35,8,"ZCLAW",white);text(231,8,">>> TALKING",orange);
}
function face(t,m){
    // The gallery dispatches scenes without a texture atlas to fallback.
    // Keep the full-height portrait on the same rig as the conversation.
    if(c.height>108){
        beginPose(c,t);
        compact=false;
        draw(t,m,min(1,max(0,1.36-abs(t%3.17-1.32)/.125)));
        return;
    }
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

function backdrop(ctx){
    compact=ctx.height===108;
    if(!compact){crt();return}
    ctx.clear(0x120607);
    // Dim inner bezel and a small bank of phosphor status lights.
    rect(2,18,300,87,0x220c08);
    rect(5,20,294,83,0x170809);
    rect(9,22,286,79,glass[period]);
    // Window reflected in the bevel, not in the moving face layer.
    const x=period===2?198:33;
    ctx.strokeQuad(x-18,33,x-14,24,x,24,2,glint[period]);
    line(x+3,24,x+19,24,glint[period]);
    for(let i=0;i<5;i++)rect(261+i*7,93,5,2,0x6a2c16);
}
function motion(p,t){
    p.yaw=.18*sin(1.48*t);
    p.pitch=.07*cos(t*2.13);
    p.roll=.024*sin(1.4*t)+(expression==="wink"?-.095:expression==="puzzled"?.07:0);
    p.x=(compact?68:152)+14*p.yaw;
    p.y=(compact?90:82)-20*p.pitch;
}
let spread=0,stretch=0,balance=0,curl=0;
let last=-1,phase=0,nextChange=0,tempo=1,pace=1,aim=0,gazeShift=0;
let neckSpeed=0,flow=0;
function advanceGlass(t){
    const gap=t-last;
    // Do not integrate sleep time or reuse velocity on a timeline rewind.
    if(last<0||gap<0||gap>.8){
        phase=t*(2*Math.PI/4.8);
        stretch=.5-.5*cos(phase);
        neckSpeed=flow=aim=gazeShift=0;
        tempo=pace=1;
        nextChange=t;
    }else if(gap===0)return;
    else{
        if(t>=nextChange){
            // One slow change of intent, never independent per-frame noise.
            nextChange=t+1.15+randomBelow(155)*.01;
            pace=.86+randomBelow(29)*.01;
            aim=(randomBelow(21)-10)*.25;
        }
        const steps=Math.ceil(gap*30),dt=gap/steps;
        for(let i=0;i<steps;i++){
            tempo+=(pace-tempo)*dt*2.6;
            gazeShift+=(aim-gazeShift)*dt*4;
            phase+=dt*tempo*(2*Math.PI/4.8);
            // Surface tension restores the waist after a pull. Viscosity
            // damps its velocity; displaced glass bulges into the lobes.
            const pull=.5-.5*cos(phase);
            neckSpeed+=dt*(26*(pull-stretch)-8*neckSpeed);
            stretch=max(0,min(1,stretch+dt*neckSpeed));
            flow+=dt*(neckSpeed-flow)*3;
        }
    }
    last=t;
    spread=.5-.5*cos(phase);
    balance=.16+.045*sin(phase*.73)+.02*flow;
    curl=.73*sin(phase*1.27-.6)+.24*flow;
}
// The two lobes meet at the same height and slope. On the outside,
// taper the egg and bend its tip with a delayed ripple.
function lobe(s,d,h,border,color){
    const origin=offset+scale*faceX(0,-2);
    const dx=scale*(faceX(1,-2)-faceX(0,-2));
    const dy=scale*(faceY(1,-2)-faceY(0,-2));
    const base=scale*faceY(0,-2);
    const gain=scale*(faceY(0,0)-faceY(0,-1));
    const waist=h*(.71-.61*stretch)+border;
    const crown=h*(1-s*balance+.22*(spread-stretch))+border;
    const width=(34-4*spread)*(1-s*balance*.87)+border;
    const end=origin+s*(d+width)*dx;
    const last=R(max(origin,end));
    for(let x=R(min(origin,end));x<last;x++){
        const u=abs((x+.5-origin)/dx);
        let r,bend;
        if(u<d){
            const f=u/d,t=f*f*(3-2*f);
            r=waist+(crown-waist)*t;
            bend=s*curl*t;
        }else{
            const f=(u-d)/width;
            r=crown*Math.sqrt(max(0,1-f*f))*(1-(.19+s*.09*curl)*f*f);
            bend=s*curl+f*f*(1.4+s*.7+curl);
        }
        const y=base+s*u*dy+gain*h*.13*bend;
        const radius=gain*r;
        const top=R(y-radius);
        c.fillRect(x,top,1,max(1,R(y+radius)-top),color);
    }
}
function paint(side,yaw,pitch,m,blink){
    const k=expression,joy=k==="happy"||k==="laugh";
    const aperture=k==="deadpan"?12:k==="focus"?15:k==="smug"?13:k==="shock"?30:26;
    const h=R(aperture*(1-blink));
    const d=k==="wink"?36:32+15*spread;
    // Limit centre separation to two LCD rows, including the rig's roll.
    const tilt=faceY(d-4,0)-faceY(0,0),rise=faceY(0,1)-faceY(0,0);
    const drift=tilt+rise*curl*h*.13;
    const pupilOffset=(max(-1/scale,min(1/scale,drift))-tilt)/rise;
    // Both lobes share one outline. Finish each colour before the next.
    if(!joy&&h>=3){
        for(let layer=compact&&period===3?3:2;layer>=0;layer--){
            const color=layer===3?0x38110c:layer===2?(compact?phosphor[period]:0x5d1c0d):
                layer===1?amber:cream;
            if(k==="wink")faceOval(d,-2,39+2*layer,h+2*layer,color);
            else for(let s=-1;s<=1;s+=2)lobe(s,d,h,2*layer,color);
        }
    }
    for(let s=-1;s<=1;s+=2){
        const x=d*s;
        const size=k==="wink"?1:1-s*balance;
        const slant=k==="worry"?8:k==="focus"?-7:k==="puzzled"?-5*s:0;
        const by=k==="shock"?-39:k==="deadpan"?-33:
            k==="puzzled"?-36+7*s:
            k==="curious"||k==="smug"?-36+4*s:-37-(size-1)*h;
        faceStroke(x-19*s,by-slant,x,by-14,x+19*s,by+slant,7,0x742707);
        faceStroke(x-19*s,by-slant,x,by-14,x+19*s,by+slant,4,amber);
        if(k==="laugh"){
            faceStroke(x+17*s,-14,x,-7,x-13*s,0,8,amber);
            faceStroke(x-13*s,0,x,5,x+17*s,10,8,amber);
        }else if(joy||k==="wink"&&s<0){
            faceStroke(x-22,5,x,-23,x+22,5,10,amber);
            faceStroke(x-22,5,x,-23,x+22,5,6,cream);
        }else if(h<3)faceStroke(x-25,0,x,3,x+25,0,5,amber);
        else{
            const gaze=x+look-s*4;
            const radius=(k==="shock"?10:18)*size;
            // Both pupils move with spread. Keep the solo wink independent.
            const aspect=k==="wink"?.72:1-.56*spread;
            const half=min(radius*aspect,h*.69*size);
            const y=k==="wink"?-2:-2+s*pupilOffset;
            faceShape(pupil,gaze,y,radius,half,0x251012);
            if(h>10&&k!=="deadpan"){
                const shine=min(4*size,half*.48);
                faceOval(gaze-4,y-half*.35,shine,shine,white);
                faceOval(gaze+5,y+half*.32,min(2,half*.35),min(2,half*.35),amber);
            }
        }
        if(k!=="deadpan"&&k!=="focus")
            for(let j=0;j<3;j++){
                const u=x+s*(25+j*9);
                faceStroke(u,29,u-4,33,u-8,37,4,amber);
            }
    }
    if(k==="worry")faceStroke(-14,42,0,26-m,14,42,5,amber);
    else if(k==="puzzled")faceStroke(-17,41,-9,30-m,6,36,5,amber);
    else if(k==="think")faceOval(9,37,9,3+m,amber);
    else if(k==="happy")faceStroke(-18,32,0,52+m,18,32,6,amber);
    else if(k==="deadpan"||k==="focus"||k==="smug")
        faceStroke(-12,37,0,k==="smug"?52:37+2*m,12,k==="smug"?33:37,5,amber);
    else{
        const gape=min(13,4+m*1.6+(k==="shock"||k==="laugh"?7:0));
        const width=k==="shock"?10:k==="curious"?6:19;
        faceOval(0,38,width+2,gape+2,amber);
        faceOval(0,38,width,gape,0x371111);
        faceOval(0,38+gape*.45,width*.65,gape*.47,0xff6748);
    }
}
const portrait=createPortrait({
    motion,contour:{radius:112,depth:0},
    layers:[{kind:"skin",z:5,paint}]
});
function draw(t,m,blink){
    advanceGlass(t);
    // After thinking, bring the pupils back to the user.
    if(returnAt===-2)returnAt=typeof soraMotion!=="undefined"&&!soraMotion?-1:t;
    const away=expression==="think"?1:returnAt<0?0:max(0,1-(t-returnAt)/.33);
    look=6*away+(1-away)*(1.2*sin(1.48*t)+gazeShift);
    portrait.draw(t,m*(.75+.45*sin(21*t)),blink);
    const h=c.height;
    for(let y=compact?22:27;y<h-4;y+=4){
        // Leave a local gap around the small mouth, rather than cutting it
        // in two with an opaque scanline.
        if(compact&&y>=76){
            rect(6,y,64,1,0x43170d);
            rect(116,y,182,1,0x43170d);
        }else rect(6,y,292,1,0x43170d);
    }
    if(compact){
        const thinking=expression==="think";
        const n=thinking?1+Math.floor(t*5)%5:m?min(5,2+R(m)):1;
        for(let i=0;i<n;i++)rect(261+i*7,93,5,2,amber);
    }
}

export default {
    id:"C1",label:"Talking...",background:crt,fallback:face,
    homeX:192,backdrop,draw,setExpression(key){
        returnAt=expression==="think"&&key!=="think"?-2:-1;
        expression=key;
    }
};
