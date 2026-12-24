import {c,rect,dot,line,pill,oval,text,white,smile,badge} from "../shared/draw.js";
import {faceOval,faceStroke,faceSprite} from "../shared/motion.js";
import {createPortrait} from "../shared/portrait.js";
import {period} from "../shared/city.js";
const {sin,cos,min,max,PI}=Math;
const blue=0x0923e5;
const page=[0xf0fbff,0xfffefc,0xfff3dc,0xc4d2fd];
const shadow=[0xc9e7f9,0xf0f2ff,0xffc991,0x94a7e2];
const reach=[94,47,151,83];
let expression="calm",listen=-1;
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

// A window casts a longer diagonal shadow on the paper in the evening.
function chatBackdrop(ctx){
    const edge=reach[period];
    ctx.clear(page[period]);
    ctx.fillTriangle(0,0,edge,0,0,95,shadow[period]);
    line(0,101,edge+10,0,shadow[period]);
    ctx.fillTriangle(304,108,304-edge,108,304,69,shadow[period]);
    ctx.fillTriangle(0,75,33,108,0,108,blue);
    ctx.fillTriangle(304,108,304,84,280,108,blue);
    line(0,68,39,107,blue);
    line(275,107,303,79,blue);
}
function motion(p,t){
    const joy=expression==="laugh"||expression==="happy";
    p.x=(c.height===108?70:94)+2*sin(t*1.48);
    p.y=(c.height===108?100:94)+2*sin(t*2.5)-(joy?2+2*cos(t*8):0);
    p.yaw=.15*sin(t*1.48);
    p.pitch=.05*cos(t*2.13);
    p.roll=.04*sin(t*1.57)+(expression==="wink"||expression==="curious"?-.14:
        expression==="puzzled"||expression==="think"?.13:0);
}
function ear(p,t,s){
    const droop=expression==="worry"?.24:expression==="shock"?-.1:0;
    // The right ear pricks up first; the heavier left tip follows later.
    const age=t-listen-(s<0?.16:0);
    const lift=listen>=0 && age>0 && age<.62 ? .19*sin(PI*age/.62)**2 : 0;
    return s*(droop+(c.height===108?.2:0)+(s<0?.1:-.035)-lift+.045*sin(t*2.8+s));
}
function drawEar(s){
    // Leave the clock clear even when both the head and ear tilt.
    const chat=c.height===108;
    faceSprite("floppy",0,0,-s*(chat?70:82),chat?48:67,.86,.56);
}
function face(side,yaw,pitch,m,blink){
    const k=expression;
    faceOval(0,0,54,44,blue);
    faceOval(0,0,49,39,0xffffff);
    for(let s=-1;s<=1;s+=2){
        const x=s*19;
        if(k==="deadpan"||blink>.8)
            faceStroke(x-6,-5,x,-5,x+6,-5,4,blue);
        else if(k==="laugh"){
            faceStroke(x+6*s,-11,x,-8,x-5*s,-5,4,blue);
            faceStroke(x-5*s,-5,x,-2,x+6*s,0,4,blue);
        }else if(k==="calm"||k==="wink"&&s<0)
            faceStroke(x-7,-3,x,-16+10*blink,x+7,-3,4,blue);
        else if(k==="smug")
            faceStroke(x-6,-6,x,-4,x+6,-7,4,blue);
        else{
            const h=k==="shock"?9:k==="focus"?4:k==="happy"?8:6;
            const gaze=k==="think"?3:k==="puzzled"?-2:0;
            faceOval(x+gaze,k==="think"?-9:-5,k==="shock"?6:k==="happy"?5:4,max(1,h*(1-blink)),blue);
            if(k==="happy"&&blink<.4)faceOval(x-1,-8,2,2,0xffffff);
            if(k==="puzzled"||k==="curious"){
                const y=k==="puzzled"?-17+4*s:-18;
                faceStroke(x-6,y,x,y-6,x+6,y,3,blue);
            }else if(k==="worry"||k==="focus"){
                const slope=k==="focus"?-3:3;
                faceStroke(x-6*s,-16-slope,x,-16,x+6*s,-16+slope,3,blue);
            }
        }
        if(k!=="deadpan"&&k!=="focus")
            for(let j=0;j<2;j++){
                const u=s*(27+6*j);
                faceStroke(u-2,9,u,5,u+2,1,3,blue);
            }
    }
    if(k==="shock")faceOval(0,12,7,8+m*.6,blue);
    else if(k==="curious")faceOval(0,12,4,4+m,blue);
    else if(k==="think")faceOval(5,10,5,2+m,blue);
    else if(k==="puzzled")faceStroke(-9,14,-3,6-m,6,10,4,blue);
    else if(k==="worry")faceStroke(-9,16,0,3-m,9,16,4,blue);
    else if(m||k==="laugh"||k==="happy"||k==="calm"){
        const h=5+min(5,m)+(k==="laugh"?4:0);
        // Flat upper lip and rounded chin-side arc share an opaque overlap.
        faceOval(0,10,10,h,blue);
        faceStroke(-8,10-h*.43,0,10-h*.43,8,10-h*.43,h*.77,blue);
        if(h>8)faceOval(0,14,5,2,0x7fafff);
    }else faceStroke(-7,9,0,k==="wink"||k==="smug"?18:9,7,k==="smug"?6:9,4,blue);
}
const portrait=createPortrait({
    motion,contour:{radius:54,depth:14},
    layers:[
        {asset:"shirt",parent:"world",x:94,y:147,
            paint:()=>faceSprite("shirt",c.height===108?-24:0,0,78,50)},
        {asset:"floppy",pair:true,x:13,y:-33,z:-9,angle:-.49,
            rotate:ear,lift:()=>c.height===108?8:0,paint:drawEar},
        {kind:"skin",z:6,paint:face}
    ]
});
export default {
    id:"B3",label:"Hello!",background:paper,fallback:bunny,
    homeX:192,asset:"floppy",chatBackdrop,parts:portrait.parts,
    draw(t,m,blink){
        if(listen===-2)listen=t;
        portrait.draw(t,m*(.75+.45*sin(21*t)),blink);
    },
    setExpression(key){
        listen=key==="curious"||key==="think"?-2:-1;
        expression=key;
    }
};
