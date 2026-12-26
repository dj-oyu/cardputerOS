import {c,bg,cache,rect,dot,line,pill,oval,text,smile,badge} from "../shared/draw.js";
import {faceOval,faceStroke} from "../shared/motion.js";
import {createPortrait} from "../shared/portrait.js";
import {period} from "../shared/city.js";
const {sin,cos,min,max,PI}=Math;
const blue=0x0923e5;
const white=0xffffff;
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

// Two spot inks on tinted paper. Leave the clock and caption clear.
const paperTints=[0xe3f6ff,0xdaf4ff,0xffebd4,0xc6d4fc];
const coral=0xff5052;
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
let time=0,adjust=0;
function motion(p,t){
    const joy=expression==="laugh"||expression==="happy";
    p.x=(c.height===108?102:94)+1.8*sin(t*1.48);
    p.y=(c.height===108?98:94)+1.5*sin(t*2.5)-(joy?2+2*cos(t*8):0);
    p.yaw=.1*sin(t*1.48);
    p.pitch=.05*cos(t*2.13);
    p.roll=.035*sin(t*1.57)+(expression==="wink"||expression==="curious"?-.1:
        expression==="puzzled"||expression==="think"?.105:0);
}
function ear(p,t,s){
    const age=t-listen-(s<0?.16:0);
    const lift=listen>=0 && age>0 && age<.62 ? .24*sin(PI*age/.62)**2 : 0;
    return s*((expression==="worry"?.18:expression==="shock"?-.12:0)-lift+.06*sin(t*2.8+s));
}
function drawEar(s){
    // Double strokes join at the fold. The upright ear has a short forward fold.
    for(let i=0;i<2;i++){
        const ink=i?white:blue,w=i?23:30;
        if(s<0){
            faceStroke(-5,3,-13,-17,5,-44,w,ink);
            faceStroke(5,-44,14,-38,23,-30,w-4,ink);
        }else{
            faceStroke(0,0,16,-25,33,2,w,ink);
            faceStroke(33,2,45,21,45,37,w+4,ink);
        }
    }
    if(s<0)faceStroke(7,-24,6,-28,7,-33,2,blue);
}
function shirt(){
    faceOval(0,63,37,28,blue);
    faceStroke(-16,33,-14,60,0,42,10,white);
    faceStroke(16,33,14,60,0,42,10,white);
    faceOval(0,58,2,2,white);
}
function glasses(side,yaw,pitch,m,blink){
    const k=expression,y=-3-adjust*3;
    faceStroke(-7,y,-1,y-4,7,y,4,blue);
    const gaze=k==="puzzled"?-5:k==="focus"?0:4+2.8*sin(time*1.7)+yaw*13;
    for(let s=-1;s<=1;s+=2){
        const x=s*20;
        faceOval(x,y,19,19,blue);
        faceOval(x,y,15.8,15.8,white);
        if(k==="deadpan" || blink>.82)
            faceStroke(x-6,-3,x,-3,x+6,-3,3,blue);
        else if(k==="laugh"||k==="happy"||k==="wink"&&s<0)
            faceStroke(x-7,-1,x,-14,x+7,-1,3,blue);
        else if(k==="smug")
            faceStroke(x-6,-6,x,-4,x+6,-7,3,blue);
        else{
            const h=k==="shock"?8:k==="focus"?4:6;
            faceOval(x+gaze,k==="think"?-10:-6,k==="shock"?6:4.5,max(1,h*(1-blink)),blue);
        }
        const slope=k==="worry"?4:k==="focus"?-4:k==="puzzled"?3*s:0;
        const brow=(k==="curious"||k==="shock"?-28:-24)+s*1.5;
        faceStroke(x-6*s,brow-slope,x,brow-5,x+5*s,brow+slope,2.5,blue);
    }
    faceOval(0,6,3.8,3.2,coral);
}
function paw(){
    // The fingertip follows the outside of the left lens through contact.
    const x=-48,y=29-33*adjust;
    faceStroke(-52,62,-54,44,x,y+9,23,blue);
    faceStroke(-52,62,-54,44,x,y+9,16,white);
    for(let i=0;i<2;i++){
        const ink=i?white:blue;
        faceOval(x,y+10,i?10:13,i?11:14,ink);
        if(i)faceStroke(x-2,y+13,-51,y+20,-51,y+22,11,white);
        faceStroke(x-5,y+7,x-2,y-1,x+12,y-3,i?7:13,ink);
    }
    faceStroke(x-3,y+6,x+4,y+6,x+6,y+11,2,blue);
    faceStroke(x-4,y+11,x,y+10,x+2,y+15,2,blue);
}
function face(side,yaw,pitch,m,blink){
    const k=expression;
    faceOval(0,0,52,42,blue);
    faceOval(0,0,48.5,38.5,white);
    // Hide the seams where the white ears meet the head.
    faceOval(-23,-30,10,7,white);
    faceOval(24,-30,9,7,white);
    glasses(side,yaw,pitch,m,blink);
    if(k==="calm"||k==="curious")faceOval(0,20,3,4+m,blue);
    else if(k==="shock")faceOval(0,21,6,8+m*.6,blue);
    else if(k==="think")faceOval(5,20,5,2+m,blue);
    else if(k==="puzzled")faceStroke(-9,23,-3,15-m,6,19,3,blue);
    else if(k==="worry")faceStroke(-9,25,0,12-m,9,25,3,blue);
    else if(m||k==="laugh"||k==="happy"){
        const h=4+min(4,m)+(k==="laugh"?3:0);
        faceOval(0,21,9,h,blue);
        if(h>6)faceOval(0,25,5,2,coral);
    }else faceStroke(-7,19,0,k==="wink"||k==="smug"?28:19,7,k==="smug"?16:19,3,blue);
}
const portrait=createPortrait({
    motion,contour:{radius:52,depth:14},
    layers:[
        {paint:shirt},
        {pair:true,x:24,y:-30,z:-6,rotate:ear,paint:drawEar},
        {kind:"skin",z:6,paint:face},
        {parent:"face",paint:paw}
    ]
});
export default {
    id:"B3",label:"Hello!",background:paper,fallback:bunny,
    homeX:192,clockX:180,reset(){printed=-1},chatBackdrop,parts:portrait.parts,
    draw(t,m,blink){
        if(listen===-2)listen=t;
        time=t;
        const beat=listen>=0?t-listen:t%5.6-1;
        adjust=beat<0||beat>1.45?0:sin(PI*min(1,beat/.5,(1.45-beat)/.5)/2)**2;
        portrait.draw(t,m*(.75+.45*sin(21*t)),blink);
    },
    setExpression(key){
        listen=key==="curious"||key==="think"?-2:-1;
        expression=key;
    }
};
