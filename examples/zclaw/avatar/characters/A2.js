import {c,rect,dot,line,pill,oval,spark,text,white,poly,smile,badge} from "../shared/draw.js";
import {art,offset,scale,sprite,ellipse,faceOval,faceStroke,faceShape,mouth,createRig} from "../shared/motion.js";
import {randomBelow} from "../shared/clouds.js";
import {createPortrait} from "../shared/portrait.js";
const {sin,cos,abs,max}=Math;
const ink=0x361613;
const obsidian=0x100911;
let glint=0;
let expression="calm",landscape=0;
function chatBackdrop(ctx,t){
    landscape=ctx.height;
    if(!globalThis.soraRiverFrame?.())ctx.clear(0xf9f2df);
    chest();
    const k=expression;
    if(k==="think"){
        for(let i=0;i<3;i++)dot(131+i*9,51+2*sin(t*5-i),2,0xeb581c);
    }else if(k==="puzzled"||k==="curious"){
        text(143,34+2*sin(t*3),"?",0xdc5018,2);
    }else if(k==="shock"||k==="worry"){
        text(145,33,"!",0xc13c20,2);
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
// Schedule once per frame, never in the two interpolated rig key samples.
let earDue=-1,earStart=-1,earSide=1,earGain=0,earEcho=0,earLast=-1;
function moveEars(t){
    if(globalThis.soraMotion===false||t<earLast||earDue<0){
        earStart=-1;
        earDue=globalThis.soraMotion===false?-1:t+1.4+randomBelow(35)*.1;
    }else if(t>=earDue){
        earStart=t;
        earSide=randomBelow(2)?1:-1;
        earGain=.17+randomBelow(13)*.01;
        earEcho=randomBelow(3)===0?.16+randomBelow(10)*.01:0;
        earDue=t+2.6+randomBelow(58)*.1;
    }
    earLast=t;
}
function ear(state,t,s){
    const first=s===earSide;
    const u=t-earStart-(first?0:earEcho);
    const flick=earStart<0||(!first&&!earEcho)||u<0||u>.38?0:
        earGain*(first?1:.65)*sin(u*17)*ease((.38-u)/.30);
    const tilt=expression==="worry" ? .45 : expression==="think"&&s===1 ? .30 :
        expression==="wink"&&s===1 ? -.14 : 0;
    return s*(tilt+flick);
}
const foxRig=createPortrait({
    motion(p,t){
        p.x=240+2*sin(1.48*t);
        p.y=88+2*cos(t*2.55)+(expression==="laugh"?-3*abs(sin(t*6)):0);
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
    ellipse(240,148,47,32,0x47200b);
    ellipse(240,148,45,30,0xff7823);
    for(let side=-1;side<=1;side+=2){
        ellipse(240+side*34,145,11,13,0xd64c1d);
        ellipse(240+side*33,144,11,12,0xff9237);
    }
    ellipse(240,142,24,21,0xffe2ba);
    ellipse(240,139,21,19,0xffefcf);
}
function desk(){
    const left=offset+168*scale,width=144*scale;
    rect(left,144*scale,width,10*scale,0x52251a);
    rect(left,146*scale,width,3*scale,0xe79c67);
    rect(left,149*scale,width,6*scale,0x9e5034);
}
// A2-beckon.png: the elbow stays against the chest during both curls.
// The projected length changes as the forearm rotates towards the viewer.
const arm=createRig(5);
let beatStart=-1;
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
    arm.key(k,0,-1,272,165-19*lift,-.045+.005*lift-.25*fold);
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
function drawForearm(r){
    const wz=r[31],wy=r[32];
    section(r,shaft,0,wy+1,wz,14,3);
    section(r,shaft,1,wy*.43,wz*.5,16,4);
    section(r,shaft,2,10,0,16,4);
    c.drawSpriteMesh(art.forearm,shaft.buffer,4,2,false);
}
function drawDigits(r,fold){
    const rad=fold*Math.PI/180;
    cr=cos(16*rad);sr=sin(16*rad);
    cy=cos(-14*rad);sy=sin(-14*rad);
    const wz=r[31],wy=r[32],kz=r[43],ky=r[44],tz=r[55],ty=r[56];
    // Rotate the dorsal surface with the metacarpal. The two lower
    // rings follow the toe bone and project in front of the wrist.
    section(r,digits,0,wy-9*r[33],wz+9*r[34],14,3);
    section(r,digits,1,ky-5*r[33],kz+5*r[34],14,4);
    section(r,digits,2,ky+1,kz+3,14,5);
    section(r,digits,3,(ky+ty)*.5+2,(kz+tz)*.5+3,14,5);
    section(r,digits,4,ty+3,tz,14,4);
    c.drawSpriteMesh(art.fingers,digits.buffer,4,4,false);
}
// Sample the same arm in lift space. Both sides consume the pose
// immediately, so alternating taps can share the original rig buffer.
function tapKeys(k,lift){
    const fore=.96-.59*lift;
    arm.key(k,0,-1,31+2*lift,141+29*cos(.96),-.045+.17*lift);
    arm.key(k,1,-1,0,0,fore);
    arm.key(k,2,1,0,-29,-.18*lift-fore);
    arm.key(k,3,2,10,0,.72+.2*lift);
    arm.key(k,4,3,9,0);
}
function restingPaw(side){
    const x=240+31*side;
    ellipse(x,150,15,2,0x6e2f1f);
    sprite("paw",x,141,side*35,22,-side*.045,.5,.39);
}
function tap(side,t,rise,fall,power){
    const hit=t-rise-fall;
    if(t<=0||hit>=.12)return restingPaw(side);
    const drop=max(0,(t-rise)/fall);
    const lift=power*ease(t/rise)*max(0,1-drop*drop);
    const press=power*ease(hit/.018)*ease((.12-hit)/.085);
    const r=arm.pose(lift,tapKeys);
    const x=240+side*r[7],y=r[8]+r[32];
    const h=22-5*press+5*r[34];
    // The fur yields at contact, keeping the lower edge on the desk.
    if(lift>.4)rect(offset+scale*(240+31*side-9),150*scale,18*scale,1,0x814128);
    else ellipse(240+31*side,150,15-lift*7,2,0x6e2f1f);
    sprite("paw",x,y+(22-h)*.61,side*(35+3*press),h,side*Math.atan2(r[10],r[9]),.5,.39);
}
function paws(t,m,blink){
    foxRig.draw(t,m,blink);
    if(beatStart===-2)beatStart=t;
    const beat=t-beatStart;
    // Keep the elbow behind the desk. Only the toes pass over its edge.
    const raised=beatStart>=0&&expression==="wink"&&beat>.35&&beat<2.75;
    const pose=raised?arm.pose(beat,armKeys):null;
    if(pose)drawForearm(pose);
    desk();
    if(beatStart>=0&&beat>=0){
        if(expression==="wink"&&beat<2.75){
            restingPaw(-1);
            if(pose)drawDigits(pose,foldAt(beat));
            else restingPaw(1);
            return;
        }
        if(expression==="think"||expression==="focus"){
            const fast=expression==="focus",step=fast?.20:.31;
            const phase=beat%(fast?1.85:2.52);
            const n=Math.floor(phase/step);
            if(n<(fast?6:4)){
                const side=n%2?1:-1;
                if(side===1)restingPaw(-1);
                tap(side,phase-n*step,fast?.08:.15,fast?.07:.09,fast?.38:.55);
                if(side===-1)restingPaw(1);
                return;
            }
        }else if(expression==="laugh"&&beat<.9){
            restingPaw(-1);
            if(beat<.47)tap(1,beat,.24,.10,1);
            else tap(1,beat-.47,.18,.09,.78);
            return;
        }else if(expression==="shock"&&beat<.47){
            tap(-1,beat,.12,.19,.75);
            tap(1,beat,.12,.19,.75);
            return;
        }
    }
    if(expression==="wink"||expression==="laugh"||expression==="shock")beatStart=-1;
    restingPaw(-1);
    restingPaw(1);
}
function foxParts(t,m,blink){
    moveEars(t);
    glint=2.7*sin(2.35*t);
    if(!landscape)chest();
    paws(t,m,blink);
}

export default {
    id:"A2",asset:"fox",homeX:8,chatBackdrop,label:"Build passed!",background:foxBack,fallback:fox,
    reset(){landscape=0;expression="calm";beatStart=earDue=-1},
    setExpression(key){
        const active=globalThis.soraMotion!==false &&
            (key==="wink"||key==="laugh"||key==="think"||key==="focus"||key==="shock");
        beatStart=active?-2:-1;
        expression=key;
    },
    prepare:splitArm,parts:[...foxRig.parts,"paw","forearm"],draw:foxParts
};
