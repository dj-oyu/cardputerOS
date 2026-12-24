import {c,rect,dot,line,pill,oval,spark,text,white,poly,smile,badge,bg,cache,target} from "../shared/draw.js";
import {art,offset,scale,sprite,ellipse,faceOval,faceStroke,faceShape,mouth,createRig} from "../shared/motion.js";
import {createPortrait} from "../shared/portrait.js";
import {period} from "../shared/city.js";
import {randomBelow} from "../shared/clouds.js";
const {sin,cos,abs,max}=Math;
const ink=0x361613;
const obsidian=0x100911;
let glint=0;
let expression="calm",landscape=0,season=-1;
// Sky, distant hedge, near hedge and glints, from sunrise to night.
const meadow=[
    [0xd1ecff,0x94ccad,0x4d9c80,0xfffeec],
    [0xfff1d3,0xffb04a,0xff7020,0xfffbcb],
    [0xffcfab,0xec8466,0x9a4961,0xd6501b],
    [0x293056,0x334d74,0x193855,0xffed94]
];
const motes=new Uint16Array(6*4);
function meadowLights(t){
    const tint=meadow[period][3];
    for(let i=0;i<motes.length;i+=4){
        const f=motes[i+2]+t*motes[i+3]*.01;
        const x=motes[i],y=motes[i+1];
        if(period===2){
            const u=x+8*sin(f),v=23+(y+f*5)%87;
            line(u-2,v,u+2,v+2*cos(f),tint);
            dot(u,v,1,tint);
        }else if(period===3){
            const u=x+6*cos(f*.43),v=y+5*sin(f*.6);
            dot(u,v,1,sin(f)>.25?tint:0xb58758);
            if(sin(f)>.85)spark(u,v,2,0xfffadb);
        }else if(sin(f)>.6)spark(x,y,2,tint);
    }
}

// The full-height gallery uses A2.spr. The chat view reserves the top
// band for live status and the left side for the actual conversation.
function chatBackdrop(ctx,t){
    if(landscape!==ctx.height||season!==period){
        landscape=ctx.height;
        season=period;
        const palette=meadow[period];
        for(let i=0;i<motes.length;i+=4){
            motes[i]=i%8?125+randomBelow(43):period<2?randomBelow(110):263+randomBelow(32);
            motes[i+1]=period<2?94+randomBelow(13):30+randomBelow(68);
            motes[i+2]=randomBelow(233);
            motes[i+3]=71+randomBelow(126);
        }
        target(bg);
        c.clear(palette[0]);
        for(let j=0;j<3;j++){
            const x=j*69;
            dot(x,119,36-j*4+randomBelow(6),palette[1]);
            dot(x+37,115,24-j*2+randomBelow(4),palette[1]);
        }
        dot(15,124,31,palette[2]);
        dot(82,124,22,palette[2]);
        dot(310,128,65,palette[1]);
        dot(303,133,50,palette[2]);
        oval(213,121,82,27,palette[2]);
        chest();
        for(let i=0;i<3;i++){
            const x=124+7*i;
            for(let r=0;r<4;r++)rect(x-r,22+r,4,1,0xff8a26);
        }
        target(ctx);
    }
    ctx.drawImage(cache,0,0,0,0,ctx.width,ctx.height);
    meadowLights(t);
    const k=expression;
    if(k==="think"){
        for(let i=0;i<3;i++)dot(131+i*9,51+2*sin(t*5-i),2,0xeb581c);
    }else if(k==="puzzled"||k==="curious"){
        text(143,34+2*sin(t*3),"?",0xdc5018,2);
    }else if(k==="shock"||k==="worry"){
        text(145,33,"!",0xc13c20,2);
    }else{
        spark(144,52,4+sin(t*3),0xf5791e);
        spark(277,36,3+cos(t*3),0xff9427);
    }
}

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
const sclera=[-1,.15,-.62,-.48,0,-.88,.55,-1,1,-1,.92,-.36,.63,.46,.24,.92,-.25,1,-.71,.73];
function eye(s,yaw,pitch,m,blink){
    const k=expression;
    if(k==="laugh"||k==="happy"||k==="wink"){
        faceOval(s*7,8,6,3,0xff8678);
    }
    if(k==="laugh"||(k==="wink"&&s===1)){
        faceStroke(-8,3,0,-8,8,3,4,ink);
        return;
    }
    if(k==="deadpan"){
        faceStroke(-7,-7,0,-7,7,-7,2,ink);
        faceStroke(-8,0,0,0,8,0,3,ink);
        return;
    }
    if(blink>.68){
        faceStroke(-7,1,0,2,7,1,3,ink);
        return;
    }
    const low=k==="think"||k==="smug"||k==="puzzled"&&s===1;
    const h=(low?2.8:k==="shock"?8:k==="curious"?6.5:k==="focus"?4:5.2)*(1-blink),x=-s;
    const iris=k==="think"?-3:x;
    // Sweep the outer corner up, leaving a single moving catchlight.
    if(k!=="happy"&&k!=="wink")faceOval(s*8,8,5,2,0xffab7c);
    faceShape(sclera,x,0,11*s,h,0xfffdf3);
    faceOval(iris,0,6.2,h,obsidian);
    faceStroke(x-11*s,h*.15,x,-h-1,x+12*s,-h-1,3,obsidian);
    // Trace the lower lid into the swept outer corner.
    faceStroke(x-s,h,x+7*s,h+.6,x+12*s,-h*.55,1.9,obsidian);
    if(h>2)faceOval(iris+glint,-.8,1.6,1.6,white);
    if(k==="worry"||k==="puzzled"&&s===-1)
        faceStroke(-s*7,-14,0,-8,s*7,-9,2.5,ink);
    else if(k==="focus")faceStroke(-s*8,-6,0,-10,s*7,-14,2.5,ink);
    else if(k==="smug"||k==="think"&&s===1)faceStroke(-s*7,-6,0,-9,s*7,-10,2.5,ink);
    else if(k==="shock"||k==="curious"&&s===1)faceStroke(-7,-12,0,-19,7,-12,2.5,ink);
    else if(k==="happy")faceStroke(-7,-9,0,-14,7,-9,2,ink);
}
function muzzle(s,yaw,pitch,m){
    const k=expression;
    if(k==="shock")faceOval(0,1,4,6+m*.5,ink);
    else if(k==="laugh")mouth(0,1,10,4+m*.25,ink);
    else if(k==="happy"||k==="wink")mouth(0,0,8,2.5+m*.5,ink);
    else if(k==="curious")mouth(0,0,5,2+m,ink);
    else if(k==="puzzled")mouth(0,0,5,4+m,ink);
    else if(m)mouth(0,0,8,m,ink);
    else if(k==="worry"){
        faceStroke(-7,1,-4,-4,0,1,2.5,ink);
        faceStroke(0,1,4,-4,7,1,2.5,ink);
    }
    else if(k==="think")faceStroke(-6,1,-3,-3,2,-1,2,ink);
    else if(k==="focus")faceStroke(-5,1,0,-2,5,1,2,ink);
    else if(k==="deadpan")faceStroke(-5,0,0,0,5,0,2,ink);
    else faceStroke(-8,-2,0,6,8,k==="smug"?-5:-2,2.5,ink);
}
function ear(state,t,s){
    // A short alert flick, then a quieter answer from the other ear.
    const flick=(s===1 ? .23 : .15)*max(0,cos(1.72*t+(s===1?0:-.44)))**32;
    const tilt=expression==="worry" ? .45 : expression==="think"&&s===1 ? .30 :
        expression==="wink"&&s===1 ? -.14 : 0;
    return s*(tilt+flick);
}
const foxRig=createPortrait({
    motion(p,t){
        p.x=240+2*sin(1.48*t);
        p.y=100+2*cos(t*2.55)+(expression==="laugh"?-3*abs(sin(t*6)):0);
        p.roll=(expression==="curious"||expression==="wink" ? .16 :
            expression==="puzzled"?-.22:-.085)+.08*sin(1.48*t);
        p.yaw=expression==="think"?-.24+.05*sin(t):.23*sin(1.48*t);
        p.pitch=.105*cos(t*2.13);
    },
    contour:{radius:72,depth:30,profile:[.8,1,1,1,.85]},
    layers:[
        {asset:"ear",pair:true,x:29,y:-21,z:-10,w:45,h:56,ax:.52,ay:.85,
            // The chat status strip crosses only the right ear at full tilt.
            // Seat both roots slightly deeper to preserve the ear silhouette.
            perspective:250,angle:-.10,rotate:ear,lift:()=>landscape?11:0},
        {kind:"skin",asset:"fox",z:24,w:121,h:98,ay:.565},
        {parent:"face",pair:true,x:21,y:4,paint:eye},
        {parent:"face",y:15,paint:()=>faceOval(0,0,4,2.5,0x321109)},
        {parent:"face",x:1,y:24,paint:muzzle}
    ]
});
function chest(){
    ellipse(240,144,39,19,0x47200b);
    ellipse(240,144,36,17,0xff8023);
    ellipse(240,144,24,14,0xffefcf);
}
// A2-beckon.png: the elbow stays against the chest during both curls.
// The projected length changes as the forearm rotates towards the viewer.
const arm=createRig(5);
let start=-1;
function ease(x){
    x=Math.min(1,max(0,x));
    return x*x*(3-2*x);
}
function liftAt(u){return ease((u-.35)/.48)*ease((2.75-u)/.52)}
function foldAt(u){
    const phase=Math.min(2,max(0,(u-.83)/.70));
    return .5-.5*cos(phase*2*Math.PI);
}
// Bone 0 places the elbow in the LCD plane. Bones 1..4 form the
// sagittal chain, with local X towards the viewer (depth) and Y down.
function armKeys(k,u){
    const lift=liftAt(u),fold=foldAt(u),curl=foldAt(u-.065);
    const fore=.96-.78*lift+.22*fold;
    // B7 relative to the neutral invitation, at maximum flexion.
    const wrist=.10+(.90-14*Math.PI/180)*fold-.18*(1-lift);
    arm.key(k,0,-1,270+7*lift,159-13*lift,-.20+.16*lift-.25*fold);
    arm.key(k,1,-1,0,0,fore);
    arm.key(k,2,1,0,-29,wrist-fore);
    arm.key(k,3,2,10,0,.91-.24*fold+.28*curl);
    arm.key(k,4,3,9,0);
}
// Split the existing sprite once at the toe shadow. The near surface
// can occlude the forearm as the wrist turns without pulling the elbow.
function splitArm(set){
    const src=set.forearm,header=new Uint16Array(src,0,2);
    const mid=src.byteLength/2-2;
    set.fingers=src.slice(0,4+mid);
    set.forearm=src.slice(mid);
    const a=new Uint16Array(set.fingers,0,2),b=new Uint16Array(set.forearm,0,2);
    b[0]=header[0];
    a[1]=b[1]=header[1]/2;
    // Fade the orange flap beyond the last toe into the underlying fur.
    // The shadow below all three toes ends at the cut. Keep their ink opaque.
    const pixels=new Uint8Array(set.fingers,4);
    for(let y=0;y<a[1];y++)for(let x=0;x<a[0];x++){
        const side=ease((x-29)/4)*ease((y-13)/14);
        const hem=ease((y-29)/2);
        const alpha=(1-side)*(1-hem);
        if(alpha===1)continue;
        const p=(y*a[0]+x)*4;
        // Premultiplied BGRA requires the same weight on all four channels.
        for(let k=0;k<4;k++)pixels[p+k]=Math.round(pixels[p+k]*alpha);
    }
}
const shaft=new Int16Array(3*5*2),digits=new Int16Array(5*5*2);
let cr=1,sr=0,cy=1,sy=0;
function section(r,grid,row,y,z,half,roundness){
    const depth=180;
    for(let i=0;i<=4;i++){
        const f=i*.5-1;
        let lateral=f*half,d=z-roundness*f*f,vertical=y;
        if(grid===digits){
            const v=y-r[32],dz=d-r[31];
            const turned=lateral*cy+dz*sy;
            d=r[31]+dz*cy-lateral*sy;
            lateral=turned*cr-v*sr;
            vertical=r[32]+turned*sr+v*cr;
        }
        const magnify=depth/(depth-d);
        const x=lateral*magnify,dy=vertical*magnify;
        const j=(row*5+i)*2;
        grid[j]=Math.round(16*(offset+scale*(r[7]+r[9]*x-r[10]*dy)));
        grid[j+1]=Math.round(16*scale*(r[8]+r[10]*x+r[9]*dy));
    }
}
function drawArm(r,fold){
    const rad=fold*Math.PI/180;
    cr=cos(16*rad);sr=sin(16*rad);
    cy=cos(-14*rad);sy=sin(-14*rad);
    const wz=r[31],wy=r[32],kz=r[43],ky=r[44],tz=r[55],ty=r[56];
    section(r,shaft,0,wy+1,wz,14,3);
    section(r,shaft,1,wy*.43,wz*.5,16,4);
    section(r,shaft,2,10,0,16,4);
    c.drawSpriteMesh(art.forearm,shaft.buffer,4,2,false);
    // Rotate the dorsal surface with the metacarpal. The two lower
    // rings follow the toe bone and project in front of the wrist.
    section(r,digits,0,wy-9*r[33],wz+9*r[34],14,3);
    section(r,digits,1,ky-5*r[33],kz+5*r[34],14,4);
    section(r,digits,2,ky+1,kz+3,14,5);
    section(r,digits,3,(ky+ty)*.5+2,(kz+tz)*.5+3,14,5);
    section(r,digits,4,ty+3,tz,14,4);
    c.drawSpriteMesh(art.fingers,digits.buffer,4,4,false);
}
function paws(t,m,blink){
    if(start===-2)start=t;
    const u=t-start;
    if(u>=2.75||u<0)start=-1;
    foxRig.draw(t,m,blink);
    sprite("paw",210,144,-32,19,.08,.5,.39);
    if(start<0||u<=.35){
        sprite("paw",266,143,32,19,-.07,.5,.39);
        return;
    }
    drawArm(arm.pose(u,armKeys),foldAt(u));
}
function foxParts(t,m,blink){
    glint=2.7*sin(2.35*t);
    if(!landscape)chest();
    paws(t,m,blink);
}

export default {
    id:"A2",asset:"fox",homeX:8,chatBackdrop,label:"Build passed!",background:foxBack,fallback:fox,
    reset(){landscape=0;expression="calm";start=-1},
    beckon(){start=-2},
    setExpression(key){expression=key},
    prepare:splitArm,parts:[...foxRig.parts,"paw","forearm"],draw:foxParts
};
