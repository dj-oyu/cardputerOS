import {c,rect,dot,line,pill,oval,spark,text,white,poly,smile,badge} from "../shared/draw.js";
import {sprite,ellipse,faceOval,arcEye,mouth} from "../shared/motion.js";
import {createPortrait} from "../shared/portrait.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;

function foxBack(){
    c.clear(0xfff1d3);badge("A2",0xf65519,white);text(34,8,"ZCLAW",0x532218);
    rect(74,10,212,1,0xfa5a17);
    for(let i=0;i<4;i++)dot(i*19,113,22+8*cos(i),0xff8b24);
    pill(13,25,155,58,13,0x4b1d19);pill(15,27,151,54,11,0xfff8df);
    poly(126,79,0x4b1d19,[0,2,22,2,31,13]);
    poly(127,78,0xfff8df,[0,1,19,1,25,10]);
    dot(37,53,12,0x8fbb2a);
    for(let i=0;i<4;i++){line(30,53+i,35,57+i,white);line(35,57+i,44,46+i,white)}
    text(56,36,"BUILD",0x50201a,2);text(56,57,"PASSED!",0x50201a,2);
}
function fox(t,m){
    const x=240+3*sin(2*t),y=64+3*cos(4*t),red=0xff5721,b=0x4a1a17;
    for(const s of [-1,1]){
        const tip=s*(39+6*sin(4*t+s));
        poly(x,y,b,[s*47,0,tip,-49,s*10,-21]);poly(x,y,red,[s*44,0,tip,-44,s*11,-18]);
        poly(x,y,white,[s*39,-12,tip,-34,s*22,-15]);
    }
    oval(x,y,49,37,b);oval(x,y,46,35,red);
    for(const s of [-1,1]){
        poly(x,y,red,[s*41,-4,s*58,9,s*45,12,s*54,20,s*25,23]);
        oval(x+s*17,y+19,23,15,white);
        smile(x+s*21,y-4,8,b);oval(x+s*31,y+5,5,2,0xffab7c);
        oval(x+s*25,100,14,10,b);oval(x+s*25,100,12,8,white);
        rect(x+s*25,99,1,5,b);
    }
    oval(x,y+6,5,3,b);oval(x,y+19,8,5+m,b);oval(x,y+22+m,5,2,0xff8792);
    if(sin(t*4)>0)spark(183,26,5,0xfb8119);
}
const foxRig=createPortrait({
    motion(p,t){
        p.x=240+2*sin(1.48*t);
        p.y=100+2*cos(t*2.55);
        p.roll=-.085+.08*sin(1.48*t);
        p.yaw=.23*sin(1.48*t);
        p.pitch=.105*cos(t*2.13);
    },
    contour:{radius:72,depth:30,profile:[.8,1,1,1,.85]},
    layers:[
        {asset:"ear",pair:true,x:31,y:-21,z:-10,w:43,h:56,ax:.51,ay:.86,
            perspective:250,angle:.12,rotate:(_,t,s)=>s*.23*max(0,cos(4*t+s))**12},
        {kind:"skin",asset:"fox",z:24,w:121,h:94},
        {parent:"face",pair:true,x:21,y:4,paint:()=>arcEye(0,0,8,0x24110e)},
        {parent:"face",y:12,paint:()=>faceOval(0,0,4,2,0x321109)},
        {parent:"face",x:1,y:23,paint:(s,yaw,pitch,m)=>mouth(0,0,9,m,0x441311)}
    ]
});
function foxParts(t,m,blink){
    ellipse(240,144,39,19,0x47200b);
    ellipse(240,144,36,17,0xff8023);
    ellipse(240,144,24,14,0xffefcf);
    foxRig.draw(t,m,blink);
    for(let s=-1;s<=1;s+=2)sprite("paw",240+s*27,142+sin(t*2+s),s*34,27,-s*.09);
}

export default {
    id:"A2",label:"Build passed!",background:foxBack,fallback:fox,
    parts:[...foxRig.parts,"paw"],draw:foxParts
};
