import {c,text} from "../shared/draw.js";
import {scale,offset,ellipse} from "../shared/motion.js";
import {createPuppet} from "../shared/puppet.js";
const {sin,cos,PI,round:R}=Math;
const parts=["miniFace","miniWink","miniSleep","miniFocus","miniLaugh","miniLeg",
    "miniCoat","miniSleeve","miniHand","miniBent","miniSit","miniLaptop","miniDock"];
function pulse(t,d){
    return t>=0&&t<d?sin(PI*t/d)**2:0;
}
function face(t){return t%3.1<.13?"miniSleep":"miniFace"}

// Local (0,0) is the floor. Feet stay planted while the upper body leans.
const wave=createPuppet(8,(bone,t)=>{
    const u=t%3.2,hello=pulse(u,2.2);
    bone(0,-1,0,-24+.6*sin(3*t),-.075*hello);
    bone(1,-1,-5,-18,.11);
    bone(2,-1,5,-18,-.11);
    bone(3,0,0,-10,.055*sin(t*2.1)-.095*hello);
    bone(4,0,-9,-6,.56+hello*1.38+.23*sin(12*t)*hello);
    bone(5,4,0,11,.04+hello*(.44+.56*sin(12*t-.65)));
    bone(6,0,8,-6,-.49-.16*sin(3*t));
    bone(7,6,0,11,-.1);
},(part,t)=>{
    part(1,"miniLeg",11,20,.58,.08);part(2,"miniLeg",-11,20,.58,.08);
    part(6,"miniSleeve",9,15,.5,.16);part(7,"miniHand",8,8,.5,.16);
    part(0,"miniCoat",23,20);
    part(3,t%3.2<1.9?"miniLaugh":face(t),42,35,.5,.85);
    part(4,"miniSleeve",9,15,.5,.16);part(5,"miniHand",8,8,.5,.16);
});

const wink=createPuppet(6,(bone,t)=>{
    const u=t%3.6,pose=pulse(u-.42,1.24),bounce=pulse(u-.38,.55);
    bone(0,-1,0,-17+.64*sin(3*t)-bounce,.054*pose);
    bone(1,-1,-5,-12,.08);bone(2,-1,5,-12,-.08);
    bone(3,0,0,-7,.145*pose-.038*sin(2*t));
    bone(4,0,-8,-2,.6-.26*pose);
    bone(5,0,8,-2,-.6+.26*pose);
},(part,t)=>{
    part(1,"miniLeg",10,14,.55,.1);part(2,"miniLeg",-10,14,.55,.1);
    part(0,"miniCoat",23,17);
    part(4,"miniBent",12,11,.3,.2);part(5,"miniBent",-12,11,.3,.2);
    part(3,t%3.6>.65&&t%3.6<1.37?"miniWink":face(t+.5),49,41,.5,.85);
});

const perch=createPuppet(7,(bone,t)=>{
    const sway=sin(3.9*t);
    bone(0,-1,0,0);
    bone(1,0,-13,-23+.53*sin(t*2.3),.045*sway);
    bone(2,1,0,-8,-.11+.074*sin(t*2));
    bone(3,1,8,-5,-.52);
    bone(4,0,-23,-19,.34+.28*sway);
    bone(5,0,-14,-19,.25+.23*sin(3.9*t-.61));
    bone(6,0,2,-16,-.94);
},(part,t)=>{
    part(0,"miniDock",77,19,.5,1);
    part(3,"miniSleeve",9,14,.5,.18);
    part(6,"miniHand",8,7,.5,.23);
    part(1,"miniCoat",23,20);
    part(2,face(t+1),42,35,.5,.86);
    part(4,"miniLeg",11,19,.58,.1);part(5,"miniLeg",11,18,.58,.1);
});

const code=createPuppet(6,(bone,t)=>{
    const rest=pulse(t%4.2-2.95,1.25),tap=(1-rest)*sin(t*18);
    bone(0,-1,0,-19+.5*sin(3*t));
    bone(1,-1,0,-1);
    bone(2,0,0,-10,-.085+.104*rest+.018*cos(t*9));
    bone(3,0,-11,-4,.09+.164*tap);
    bone(4,0,9,-4,-.09+.14*tap);
    bone(5,-1,6,-8);
},(part,t)=>{
    part(1,"miniSit",42,21,.5,1);
    part(0,"miniCoat",25,22);
    part(2,t%4.2>3.3&&t%4.2<3.94?"miniFace":"miniFocus",44,37,.5,.87);
    part(4,"miniBent",-18,13,.29,.25);
    part(3,"miniBent",19,14,.29,.25);
    part(5,"miniLaptop",32,21,.33,.95);
});

const nap=createPuppet(7,(bone,t)=>{
    const breath=sin(2*t),kick=pulse(t%4.8-1.1,1.5);
    bone(0,-1,4,-17-.65*breath,-.02*breath);
    bone(1,0,12,0,-1.98-.43*kick);
    bone(2,0,10,3,-1.83-.3*kick);
    bone(3,0,-17,1,.04*breath-.08);
    bone(4,-1,-26,-14,.05);
    bone(5,-1,0,-14,-.05);
    bone(6,-1,0,-5);
},(part)=>{
    part(6,"miniDock",79,12);
    part(1,"miniLeg",11,22,.5,.13);
    part(2,"miniLeg",11,21,.5,.13);
    part(0,"miniCoat",29,15);
    part(4,"miniBent",20,12);part(5,"miniBent",-20,12);
    part(3,"miniSleep",44,36,.5,.89);
});

// At 17 px the full head loses its eyes. Author the small dock badge
// directly at display resolution and keep it on whole pixels.
function prepare(set){
    const rows=[
        "    #### ####    ",
        "   #woo###woo#   ",
        "  ##ooo###ooo##  ",
        "  #b###bbb###b#  ",
        " #bwwbbbwbbwbbb# ",
        " #wbbbsbbsbbbwb# ",
        "##bbsbssbbbsbbb##",
        "#obsssssssssssbo#",
        "#obs##sssss##sbo#",
        "#obs##sssss##sbo#",
        "#obsssssssssssbo#",
        " ##bsss###sssb## ",
        "  #bbsssssssbb#  ",
        "   ###########   "
    ];
    const colors={"#":0x0a123f,w:0xe2feff,o:0xff8a16,b:0x488eff,s:0xffd9c2};
    const pixels=new Uint32Array(1+17*14);
    pixels[0]=17+(14<<16);
    for(let j=0;j<14;j++)for(let i=0;i<17;i++){
        const rgb=colors[rows[j][i]];
        if(rgb)pixels[1+j*17+i]=0xff000000|rgb;
    }
    set.miniBadge=pixels.buffer;
}
const icon=createPuppet(2,(bone,t)=>{
    const u=t%3.8;
    bone(0,-1,-9,-21-6*pulse(u-.15,.67),.1*sin(t*3.3));
    bone(1,-1,24.5,-13-R(5*pulse(u-.69,.57)));
},(part,t)=>{
    part(0,t%3.8<.8?"miniWink":face(t+.9),42,35);
    part(1,"miniBadge",17,14);
});

export const chibis=[wave,wink,perch,code,nap,icon];
const labels=["Wave","Wink","Sit","Code","Nap","Icon"];
function board(ctx){
    ctx.clear(0x101933);
    for(let i=0;i<6;i++){
        const x=offset+scale*(2+i%3*101),y=scale*(2+(i<3?0:77));
        ctx.fillRect(R(x),R(y),R(98*scale),R(73*scale),i%2?0xc2e1fa:0xdceeff);
        ctx.drawLabel(labels[i],R(x+3),R(y),16,0x324776,1);
    }
}
function draw(t){
    ellipse(52,69,18,2,0x9bbdda);ellipse(153,69,15,2,0x90b7df);
    for(let i=0;i<6;i++)chibis[i](52+i%3*101,i<3?69:146,t);
    const u=t%2.5;
    if(u<2.05)text(offset+scale*(164+4*u),scale*(109-7*u),"Z",0x304a81);
}
export default {
    id:"Chibi",name:"Sora mini",label:"ちびソラ",asset:"miniFace",parts,prepare,backdrop:board,draw,
    background(){c.clear(0x101933)},fallback(){c.drawLabel("Sora sprites missing",12,40,250,0xffffff,1)}
};
