import {c,rect,dot,oval,spark,text,white,smile,target,bg,cache,mixRGB} from "../shared/draw.js";
import {art,scale,offset,faceFrame,faceOval,faceStroke,faceShape,mouth,createRig,createFlow,createSkinGrid,residentPose} from "../shared/motion.js";
import {period} from "../shared/clock.js";
import {randomBelow} from "../shared/clouds.js";
const {sin,cos,round:R,abs,atan2,PI}=Math;
const ink=0x261347;
let expression="calm",landscape=0,light=-1;
const water=[
    [0x669cc7,0x353875,0xadeaff],
    [0x298dc1,0x1f2369,0x99fff7],
    [0xd674a5,0x442160,0xffd2c0],
    [0x171238,0x231644,0x9dedff]
];
const plankton=new Uint16Array(8*3);
const rays=new Uint16Array(3*3),bubbles=new Uint16Array(16*4);
const beams=[],spots=[];

// Small premultiplied masks. Native bilinear sampling softens the edges
// without per-pixel JS or another offscreen canvas.
function mask(bank,index,w,h,color,peak,beam){
    let pixels=bank[index];
    if(!pixels){
        pixels=bank[index]=new Uint8Array(4+w*h*4);
        pixels[0]=w;pixels[2]=h;
    }
    for(let y=0,p=4;y<h;y++){
        const v=y/(h-1),width=.62+.38*v;
        for(let x=0;x<w;x++){
            const u=2*x/(w-1)-1;
            let opacity;
            if(beam){
                // Broad, slightly folded sheet with feathered side edges.
                const q=u/width,edge=Math.min(1,Math.max(0,(1-abs(q))*2.4));
                const fold=.8+.14*sin(6*q+v)+.06*cos(12*q-2*v);
                opacity=edge*edge*(3-2*edge)*fold*(1-v)*(1-v)*(1+1.4*v);
            }else{
                const f=Math.max(0,1-u*u-(2*v-1)*(2*v-1));
                opacity=f*f;
            }
            const a=R(peak*opacity);
            pixels[p++]=R((color&255)*a/255);
            pixels[p++]=R(((color>>8)&255)*a/255);
            pixels[p++]=R((color>>16)*a/255);
            pixels[p++]=a;
        }
    }
}
function surfaceHeight(x,t){
    return .58*sin(x*.064-t*1.43)+.24*sin(x*.139+t*1.91)+.37*current(x*.029-t*.55,23);
}
function shafts(ctx,t){
    const swell=current(t*.38,8);
    for(let i=0;i<rays.length;i+=3){
        const x=rays[i]+5*swell+3*current(t*.67,9+i);
        const h=surfaceHeight(x,t);
        // A crest on the sunward side shades the entry point. The same
        // travelling wave successively dims neighbouring shafts.
        const ridge=surfaceHeight(x+(period===2?-10:10),t);
        const shade=Math.min(1,Math.max(0,(ridge-h)*.89+.13));
        const level=R((1-.81*shade)*(16+3*current(t*.62,10+i)));
        const angle=(period===2?-.38:.36)+.073*swell+.055*(ridge-h);
        const length=rays[i+2],width=rays[i+1]*(1+.12*h);
        // Keep the tilted top edge above the visible waterline.
        ctx.drawSprite(beams[level].buffer,x-.5*length*sin(angle),
            -24+.5*length*cos(angle),width,length,angle);
    }
}

// x, y, vx, vy in pixels and pixels/s. Integrate at 10 Hz, interpolate
// for display. All neighbours see the same state during a step.
const speciesSize=8,split=speciesSize*4,cohesion=.32;
let school=new Float32Array(2*split),nextFish=new Float32Array(school.length);
let fishTick=-1;
function seedFish(){
    for(let i=0;i<school.length;i+=4){
        const side=i<split?1:-1;
        school[i]=(side>0?77:245)+current(i,25)*37;
        school[i+1]=(side>0?36:70)+current(i,26)*15;
        school[i+2]=side*(12+current(i,27)*5);
        school[i+3]=current(i,28)*6;
    }
}
function stepFish(t,group){
    for(let i=group*4;i<school.length;i+=12){
        const x=school[i],y=school[i+1],vx=school[i+2],vy=school[i+3];
        const first=i<split;
        let ax=0,ay=0,n=0,avoidX=0,avoidY=0,others=0;
        for(let j=0;j<school.length;j+=4){
            if(i===j)continue;
            const dx=school[j]-x,dy=school[j+1]-y,d2=dx*dx+dy*dy;
            if(d2>36*36)continue;
            if(first!==(j<split)){
                // Avoid the other species' predicted position. A lateral
                // bias lets head-on schools pass without a standstill.
                const u=dx+.45*(school[j+2]-vx),v=dy+.45*(school[j+3]-vy);
                const pressure=1-Math.min(d2,u*u+v*v)/(30*30);
                if(pressure>0){
                    avoidX-=pressure*dx;
                    const pass=dy===0?(first?-1:1):dy>0?-1:1;
                    avoidY+=pressure*(pass*9-dy);
                    others++;
                }
                continue;
            }
            const pull=cohesion-(d2<121?11*(1-d2/121):0);
            ax+=dx*pull+(school[j+2]-vx)*1.6;
            ay+=dy*pull+(school[j+3]-vy)*1.6;
            n++;
        }
        if(n){ax/=n;ay/=n}
        if(others){
            ax+=3*avoidX/others;
            ay+=3*avoidY/others;
        }
        // Bank before reaching the edge rather than wrapping the school.
        const px=x+vx,py=y+vy;
        ax+=2*(Math.max(0,32-px)-Math.max(0,px-272))+5*current(t*.8+i,29);
        ay+=3*(Math.max(0,22-py)-Math.max(0,py-85))+9*current(t*.76+x*.022,30);
        let u=vx+.1*ax,v=vy+.1*ay;
        const speed=Math.sqrt(u*u+v*v);
        const gain=Math.min(1.12,Math.max(10,Math.min(19,speed))/Math.max(.01,speed));
        u*=gain;v*=gain;
        nextFish[i]=x+.1*vx;nextFish[i+1]=y+.1*vy;
        nextFish[i+2]=u;nextFish[i+3]=v;
    }
    if(group===2){
        const old=school;
        school=nextFish;
        nextFish=old;
    }
}
function fish(ctx,t){
    const tick=Math.floor(t*30),dt=t-Math.floor(tick/3)*.1;
    if(fishTick<0||tick<fishTick){
        seedFish();
        fishTick=tick-tick%3;
    }
    // Each third reads the same snapshot. Restart partial work after a pause.
    if(tick-fishTick>3)fishTick=tick-tick%3;
    while(fishTick<tick){
        stepFish(Math.floor(fishTick/3)*.1,fishTick%3);
        fishTick++;
    }
    for(let i=0;i<school.length;i+=4){
        const x=school[i]+dt*school[i+2],y=school[i+1]+dt*school[i+3];
        const size=7+i%3*1.4;
        ctx.drawSprite(spots[i%3].buffer,x,y,size,size*.84,0);
    }
}
function underwater(ctx,t){
    const tint=water[period][2];
    shafts(ctx,t);
    fish(ctx,t);
    for(let i=0;i<bubbles.length;i+=4){
        const f=t*bubbles[i+2]+bubbles[i+1],y=114-f%122;
        const x=bubbles[i]+4*sin(f*.095+i)+5*current(t*.62+i,21);
        const r=bubbles[i+3];
        if(r===1)rect(x,y,1,2,tint);
        else{
            ctx.strokeQuad(x-r,y,x-r,y-r*1.45,x+1,y-r,1,tint);
            ctx.strokeQuad(x+r,y-1,x+r,y+r,x-1,y+r,1,0x78b5da);
            rect(x-1,y-r,1,1,white);
        }
    }
}

function chatBackdrop(ctx,t){
    if(landscape!==ctx.height||light!==period){
        landscape=ctx.height;
        light=period;
        const palette=water[period];
        target(bg);
        for(let y=0;y<ctx.height;y++)
            rect(0,y,304,1,mixRGB(palette[0],palette[1],y/ctx.height));
        for(let i=0;i<rays.length;i+=3){
            rays[i]=60+30*i+randomBelow(30);
            rays[i+1]=92+randomBelow(37);
            rays[i+2]=124+randomBelow(27);
        }
        for(let i=0;i<20;i++)mask(beams,i,16,16,palette[2],i*(period===3?1.5:4.6),true);
        for(let i=0;i<3;i++)mask(spots,i,8,8,period===3?0x080e28:0x061a43,87+i*38,false);
        fishTick=-1;
        for(let i=0;i<bubbles.length;i+=4){
            bubbles[i]=18+randomBelow(229);
            bubbles[i+1]=randomBelow(122);
            bubbles[i+2]=6+randomBelow(13);
            bubbles[i+3]=1+randomBelow(3);
        }
        for(let i=0;i<plankton.length;i+=3){
            plankton[i]=120+randomBelow(179);
            plankton[i+1]=randomBelow(89);
            plankton[i+2]=12+randomBelow(38);
        }
        for(let i=0;i<28;i++){
            const x=randomBelow(304),y=21+randomBelow(75);
            rect(x,y,1,1,i%3?0x7b6ebd:palette[2]);
        }
        for(let s=0;s<2;s++)for(let i=0;i<5;i++){
            const x=s?304-i*16:i*16;
            dot(x,109+i*4,23,0x442777);
            dot(x-4,117+i*3,21,0x673ca5);
        }
        oval(210,105,43,3,0x36236a);
        oval(210,105,30,1,0x5c4794);
        target(ctx);
    }
    ctx.drawImage(cache,0,0,0,0,ctx.width,ctx.height);
    underwater(ctx,t);
    for(let i=0;i<plankton.length;i+=3){
        const f=plankton[i+1]+t*plankton[i+2]*.1;
        const x=plankton[i]+3*sin(f*.17),y=108-f%89;
        if(period===3&&sin(f)>0.87)spark(x,y,2,0xf4e4ff);
        else rect(x,y,1,1,water[period][2]);
    }
    spark(140,29,2+sin(t*2),0xe7dbff);
    spark(261,34,3+sin(t*3),0xfff7ed);
    spark(169,87,2+cos(t*2),0xa1ecff);
}

function space(){
    c.clear(0x181338);text(34,8,"ZCLAW",white);
    for(let i=0;i<28;i++)rect(i*83%302,17+i*41%81,1,1,0x897ac8);
    for(let s=0;s<2;s++)for(let i=0;i<5;i++)
        dot(s?304-i*13:i*13,99+4*i,24-i*2,i%2?0x543282:0x392768);
    text(126,92,"LISTENING",0xf5deff);
}
function jelly(t,m){
    const x=152+3*sin(t*2),y=40+4*sin(t*3);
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
const rig=createRig(19),current=createFlow(),bell=createSkinGrid("dome",8,6);
const strands=Array.from({length:6},()=>new Int16Array(16));
// A quick contraction and a slower refill, with a varying beat length.
function pulse(t){
    const p=t*2.35+.43*current(t*.59);
    return .5-.5*cos(p-.43*sin(p));
}
function width(t){return 1.07-.16*pulse(t)}
function rim(u,t){
    return 2.2*sin(5*u-3*t)+2.1*current(t*1.23+u,1)+3*u*current(t*.84,2);
}
function keys(k,t){
    const x=landscape?232:152,y=landscape?78:57;
    const angle=expression==="curious"||expression==="wink" ? .17 :
        expression==="puzzled"?-.18:0;
    const lift=expression==="worry"?5:expression==="shock"?-5:0;
    const jet=pulse(t-.24),drift=current(t*.56,3);
    rig.key(k,0,-1,x+4*sin(t*1.48)+3*drift,y+lift+4-10*jet,angle+.09*drift);
    const w=width(t),h=.94+.13*pulse(t);
    for(let i=0;i<6;i++){
        const u=(i-2.5)*13,len=(41+4*cos(i*2))/3;
        let parent=0,prev=0;
        for(let j=0;j<3;j++){
            const lag=t-j*.20-i*.024,id=1+3*i+j;
            const a=-u*(expression==="shock"?.014:.008)*(1.18-.89*pulse(lag))+
                .16*sin(3.1*lag+i*.76)+(.06+.045*j)*current(lag*1.22,i+4)+
                .21*current(lag*.9+u*.006,3);
            rig.key(k,id,parent,j?0:u*w,j?len:(11+rim(u/51.5,t))*h,a-prev);
            parent=id;prev=a;
        }
    }
}
function drawStrand(r,i){
    const mesh=strands[i],len=(41+4*cos(i*2))/3;
    for(let j=0;j<=3;j++){
        const p=19+i*36+12*Math.min(2,j),dx=r[p+2],dy=r[p+3];
        const x=r[p]-(j===3?len*dy:0),y=r[p+1]+(j===3?len*dx:0);
        const w=(i%2?7:8)*(1-.045*j);
        for(let side=0;side<2;side++){
            const k=4*j+side*2,d=side?w:-w;
            mesh[k]=R(16*(offset+scale*(x+d*dx)));
            mesh[k+1]=R(16*scale*(y+d*dy));
        }
    }
    c.drawSpriteMesh(art.tentacle,mesh.buffer,1,3,i%2===0);
}
// From the high inner corner down to a soft, low outer canthus.
const iris=[-.98,-.52,-.87,-.84,-.6,-1,-.2,-.98,.42,-.77,.84,-.48,
    1,-.19,1,.53,.88,.84,.58,1,-.27,.97,-.68,.79,-.94,.49];
function eye(s,blink,t){
    const x=s*19,k=expression;
    if(k==="laugh"||(k==="wink"&&s===1)){
        faceStroke(x-6,7,x,-2,x+6,7,4,ink);
    }else if(k==="deadpan"){
        faceStroke(x-6,-6,x,-6,x+6,-6,2,ink);
        faceStroke(x-6,4,x,4,x+6,4,3,ink);
    }else if(blink>.68){
        faceStroke(x-5,5,x,6,x+5,5,3,ink);
    }else{
        const u=k==="think"?x-3:x;
        const low=k==="smug"||k==="puzzled"&&s===-1;
        const h=(k==="shock"?12:low?5:k==="focus"?7:10)*(1-blink);
        const a=h*.38;
        faceShape(iris,u,2,7.6*s,h,ink);
        faceStroke(u-6*s,2-h*.86,u,2-h*1.15,u+9*s,2-h*.18,2.6,ink);
        if(h>4){
            faceShape(iris,u,2+.12*h,5.9*s,h*.78,0x51178e);
            faceOval(u,2+a,5.3,h*.51,0x9745e4);
            faceOval(u,2+.62*h,3.8,h*.23,0xde98ff);
            // Three specks drift on curved tracks inside the violet iris.
            for(let j=0;j<3;j++){
                const f=(t*(.31+j*.047)+j*.34+(s+1)*.06)%1;
                const dx=3.6*sin(6*f+j*2);
                const r=(j===0?2.1:1.4)*sin(PI*f);
                if(r>.6)faceOval(u+dx,2+h*(.66-1.32*f),r,r,j===1?0x98ffff:white);
            }
            faceOval(u-2,2-a,1.8,1.8,white);
        }
        if(k==="worry"||k==="puzzled"&&s===1)
            faceStroke(x-7*s,-16,x,-10,x+6*s,-10,2.5,ink);
        else if(k==="focus")faceStroke(x-7*s,-6,x,-10,x+6*s,-13,2.5,ink);
        else if(k==="shock"||k==="curious"&&s===1)
            faceStroke(x-6,-14,x,-20,x+6,-14,2.5,ink);
        else if(k==="think"&&s===1||k==="smug")
            faceStroke(x-6*s,-9,x,-12,x+6*s,-12,2,ink);
        else if(k==="happy")faceStroke(x-6,-11,x,-16,x+6,-11,2,ink);
    }
    if(k==="happy"||k==="laugh"||k==="wink")faceOval(s*26,13,6,3,0xff81b6);
    else faceOval(s*26,13,5,2,0xffbada);
}
function jellyBody(t){
    const rows=rig.pose(t,keys);
    for(let i=0;i<6;i++)drawStrand(rows,i);
    // As the bell contracts, the roots move inward with its rim. The free
    // ends swing a little later, while the face never leaves the bell.
    const squeeze=pulse(t);
    faceFrame(rows[7],rows[8],atan2(rows[10],rows[9]),width(t),.94+.13*squeeze);
    for(let i=0;i<=8;i++){
        const u=i/4-1,wave=rim(u,t),crown=current(t*.92+u,2);
        for(let j=0;j<=6;j++){
            const v=j/3-1;
            bell.point(i,j,51.5*u+v*v*(3*crown+4*u*squeeze),
                31.5*v+(v>0?wave*v*v:3*crown*v*v));
        }
    }
    bell.draw();
}
function jellyParts(t,m,blink){
    if(!residentPose(t,current,true,expression))jellyBody(t);
    const k=expression,think=k==="think";
    for(let s=-1;s<=1;s+=2)eye(s,blink,t);
    if(k==="shock")faceOval(0,13,3,5+m,ink);
    else if(k==="curious")mouth(0,12,4,2+m,ink);
    else if(k==="puzzled")mouth(0,13,5,4+m,ink);
    else if(k==="laugh")mouth(0,13,8,5+m*.4,ink);
    else if(k==="happy"||k==="wink")mouth(0,12,6,3+m*.5,ink);
    else if(m)mouth(0,12,6,m,ink);
    else if(k==="worry"){
        faceStroke(-6,14,-3,9,0,14,2,ink);
        faceStroke(0,14,3,9,6,14,2,ink);
    }
    else if(think)faceStroke(-5,14,-3,10,1,11,2,ink);
    else if(k==="focus")faceStroke(-4,14,0,11,4,14,2,ink);
    else if(k==="deadpan")faceStroke(-4,12,0,12,4,12,2,ink);
    else faceStroke(-5,11,0,17,5,k==="smug"?8:11,2.5,ink);
}

export default {
    id:"avatar_jelly",captionRim:0xbda6ff,name:"ゼリー",asset:"dome",homeX:8,chatBackdrop,label:"Listening...",background:space,fallback:jelly,
    reset(){landscape=0;expression="calm"},
    setExpression(key){expression=key},
    parts:["dome","tentacle"],draw:jellyParts
};
