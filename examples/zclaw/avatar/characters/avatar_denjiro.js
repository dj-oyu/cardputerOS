import {H,c,bg,rect,dot,line,oval,text,white,orange} from "../shared/draw.js";
import {beginPose,faceOval as ovalBase,faceStroke as strokeBase,faceShape,faceX,faceY,offset,scale} from "../shared/motion.js";
import {createPortrait} from "../shared/portrait.js";
import {broadcast,tune} from "../shared/cztv.js";
import {period,localSeconds} from "../shared/clock.js";
import {randomBelow} from "../shared/clouds.js";
const {sin,cos,abs,round:R,max,min}=Math;
const amber=0xff9641,cream=0xfff4da;
const pupil=[-.52,-1,.52,-1,.79,-.9,.95,-.62,1,-.28,1,.28,.95,.62,.79,.9,
    .52,1,-.52,1,-.79,.9,-.95,.62,-1,.28,-1,-.28,-.95,-.62,-.79,-.9];
const glass=[0x19131b,0x221513,0x230d08,0x100608];
const glint=[0x413648,0x583c30,0x673118,0x240e0a];
let expression="calm",compact=false,look=0,returnAt=-1;
function crt(){
    c.clear(0x140707);text(35,8,"ZCLAW",white);text(231,8,">>> TALKING",orange);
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

let reflection=null,glassPeriod=-1;
function pixel(data,i,rgb,a){
    data[i]=R((rgb&255)*a/255);
    data[i+1]=R(((rgb>>8)&255)*a/255);
    data[i+2]=R((rgb>>16)*a/255);
    data[i+3]=R(a);
}
const paneTint=[0xb2ceff,0xffe4b6,0xff944a,0xffcd86];
function reflectRoom(){
    if(!reflection){
        reflection=new Uint8Array(4+40*36*4);
        reflection[0]=40;reflection[2]=36;
    }
    // Inverse warp of a sash window on the convex faceplate. The room
    // light replaces the window after dusk. Only rebuild on clock changes.
    const night=period===3;
    for(let y=0,i=4;y<36;y++)for(let x=0;x<40;x++,i+=4){
        const u=x-11+.26*y-.006*y*y-.002*(x-24)**2;
        const v=y-5+.12*x-.0035*(x-32)**2;
        let a=0;
        if(night){
            const d=max(0,abs(u-12)-9)**2+(v-5)**2;
            a=30*max(0,1-d/30)**2+68*max(0,1-d/3);
        }else{
            const edge=min(u,27-u,v,27-v,abs(u-11)-.9,abs(v-10)-.8);
            const fade=max(0,1-v/28);
            const sun=period===2?max(0,1-((u-6)**2+(v-17)**2)/39):0;
            a=min(1,max(0,edge+.4))*(fade*(period===0?61:48)+sun*75);
        }
        pixel(reflection,i,paneTint[period],a);
    }
    glassPeriod=period;
}
// Quarter-row phase, one upward sweep per 50/3 s. The first row
// darkens sharply; the tail fades below it without changing the sweep rate.
const rows=79,tailRows=35;
let hum=null,tail=null,phaseRow=-1;
function humBar(t){
    if(typeof zclawMotion!=="undefined"&&!zclawMotion)return;
    if(!hum){
        hum=new Uint32Array(1+2*rows);
        hum[0]=(rows<<16)|2;
        tail=new Uint32Array((tailRows+1)*4);
        const bytes=new Uint8Array(tail.buffer);
        for(let i=0;i<tail.length;i++){
            const y=i/4,fade=1-max(0,y-1)/tailRows;
            pixel(bytes,4*i,0x130509,86*min(1,y)*fade*fade);
        }
    }
    const row=Math.floor(t*3*rows*4/50)%(4*rows);
    if(row!==phaseRow){
        phaseRow=row;
        hum.fill(0,1);
        for(let i=row%4;i<tail.length;i+=4){
            const j=1+2*((rows+(i-row)/4)%rows);
            hum[j]=hum[j+1]=tail[i];
        }
    }
    c.drawSprite(hum.buffer,152,61.5,286,rows,0);
}
// The phosphor fades near the corners of the curved faceplate. Bilinear
// sampling enlarges this fixed premultiplied mask, below room reflections.
let vignette=null;
function shadeCorners(){
    if(!vignette){
        const w=44,h=16;
        vignette=new Uint8Array(4+w*h*4);
        vignette[0]=w;vignette[2]=h;
        for(let y=0,i=4;y<h;y++)for(let x=0;x<w;x++,i+=4){
            const u=2*x/(w-1)-1,v=2*y/(h-1)-1;
            const edge=max(0,(u*u+v*v-.52)/1.48);
            pixel(vignette,i,0x080417,158*edge*edge*(2-edge));
        }
    }
    c.drawSprite(vignette.buffer,152,61.5,286,79,0);
}
function drawGlass(){
    if(glassPeriod!==period)reflectRoom();
    const right=period===2||period===3;
    c.drawSprite(reflection.buffer,right?149:44,51,right?-68:68,58,0);
    const rim=glint[period];
    c.strokeQuad(14,36,16,24,31,24,1.4,rim);
    c.strokeQuad(124,99,168,100,183,95,1,rim);
}
function backdrop(ctx,t){
    compact=ctx.height===108;
    if(!compact){crt();return}
    ctx.clear(0x120607);
    // Dim inner bezel and a small bank of phosphor status lights.
    rect(2,18,300,87,0x220c08);
    rect(5,20,294,83,0x170809);
    rect(9,22,286,79,glass[period]);
    const moving=typeof zclawMotion==="undefined"||zclawMotion;
    broadcast(ctx,bg,tune(localSeconds(),moving),moving?t:0);
    for(let i=0;i<5;i++)rect(261+i*7,93,5,2,0x6a2c16);
}
function motion(p,t){
    p.yaw=.18*sin(1.48*t);
    p.pitch=.07*cos(t*2.13);
    p.roll=.024*sin(1.4*t)+(expression==="wink"?-.095:expression==="puzzled"?.07:0);
    p.x=(compact?40:152)+14*p.yaw;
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
    const origin=offset+scale*(faceX(0,-2)+shift);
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
// Precompute five concentric amber bands at 16 exposure levels.
const glow=new Uint32Array(16*5);
function prepareGlow(){
    const soft=[0x301811,0x401b0d,0x54200c,0x70280c,0x9c3a0b];
    const hot=[0x331b31,0x322557,0x165063,0x853050,0xc8451c];
    for(let i=0;i<16;i++)for(let j=0;j<5;j++)for(let shift=0;shift<=16;shift+=8){
        const a=(soft[j]>>shift)&255,b=(hot[j]>>shift)&255;
        glow[i*5+j]|=R(a+(b-a)*i/15)<<shift;
    }
}
prepareGlow();
let flashAt=-1,exposure=0;
function updateGlow(t){
    if(flashAt===-2)flashAt=t;
    const elapsed=t-flashAt;
    if(flashAt<0||elapsed<0||elapsed>=.8||typeof zclawMotion!=="undefined"&&!zclawMotion){
        flashAt=-1;
        exposure=0;
        return;
    }
    const u=elapsed<.13?elapsed/.13:(.8-elapsed)/.67;
    exposure=R(15*u*u*(3-2*u));
}
let shift=0;
function faceOval(x,y,w,h,color){ovalBase(x+shift,y,w,h,color)}
function faceStroke(x,y,u,v,a,b,w,col){strokeBase(x+shift,y,u+shift,v,a+shift,b,w,col)}
const rays=[0xfff6db,0xffdc78,0x70e6bf,0x6bbbe7,0xbb76dc,0xde5367];
function star(x,y,size=1){
    const p=exposure/15;
    for(let k=0;k<4;k++){
        const a=.22+Math.PI*.5*k,dx=cos(a),dy=sin(a);
        const length=(k%2?.65:1)*24*p*size;
        for(let n=5;n>=0;n--){
            const start=n*length/6,end=(n+1)*length/6;
            const mid=(start+end)/2;
            faceStroke(x+dx*start,y+dy*start,x+dx*mid,y+dy*mid,x+dx*end,y+dy*end,(1+1.15*p)*size,rays[n]);
        }
    }
    faceOval(x,y,2.5*p*size,2.5*p*size,white);
}
function paint(side,yaw,pitch,m,blink){
    const k=expression,joy=k==="happy"||k==="laugh";
    const aperture=k==="deadpan"?12:k==="focus"?15:k==="smug"?13:k==="shock"?30:26;
    const h=R(aperture*(1-blink));
    const d=k==="wink"?36:32+15*spread;
    // Paint wide bands first so overlapping features share a single halo.
    if(compact){
        const p=exposure/15,step=1.5+1.1*p;
        for(let j=0;j<5;j++){
            const w=(5-j)*step+(4-j)*1.2*p;
            features(k,joy,h,d,m,w,glow[exposure*5+j]);
        }
        // Displace only the two narrow colour fringes in LCD pixels.
        shift=-(.46+.52*p)/scale;
        features(k,joy,h,d,m,.05,0xd34c26);
        shift=-shift;
        features(k,joy,h,d,m,.05,0x786ac2);
        shift=0;
    }
    features(k,joy,h,d,m,0,amber);
}
function features(k,joy,h,d,m,b,color){
    if(!joy&&h>=3&&b){
        const rim=shift?2:3+b;
        if(k==="wink")faceOval(d,-2,39+rim,h+rim,color);
        else for(let s=-1;s<=1;s+=2)lobe(s,d,h,rim,color);
    }
    let pupilOffset=0;
    if(!b){
        // Limit centre separation to two LCD rows, including the rig's roll.
        const tilt=faceY(d-4,0)-faceY(0,0),rise=faceY(0,1)-faceY(0,0);
        const drift=tilt+rise*curl*h*.13;
        pupilOffset=(max(-1/scale,min(1/scale,drift))-tilt)/rise;
        // Both lobes share one outline. Finish each colour before the next.
        if(!joy&&h>=3){
            for(let layer=compact?1:2;layer>=0;layer--){
                const color=layer===2?0x5d1c0d:
                    layer===1?amber:cream;
                if(k==="wink")faceOval(d,-2,39+2*layer,h+2*layer,color);
                else for(let s=-1;s<=1;s+=2)lobe(s,d,h,2*layer,color);
            }
        }
    }
    for(let s=-1;s<=1;s+=2){
        const x=d*s;
        const size=k==="wink"?1:1-s*balance;
        const slant=k==="worry"?8:k==="focus"?-7:k==="puzzled"?-5*s:0;
        const by=k==="shock"?-39:k==="deadpan"?-33:
            k==="puzzled"?-36+7*s:
            k==="curious"||k==="smug"?-36+4*s:-37-(size-1)*h;
        if(!b)faceStroke(x-19*s,by-slant,x,by-14,x+19*s,by+slant,7,0x742707);
        faceStroke(x-19*s,by-slant,x,by-14,x+19*s,by+slant,b&&!shift?5+b*1.6:4,color);
        if(k==="laugh"){
            faceStroke(x+17*s,-14,x,-7,x-13*s,0,8+b*1.6,color);
            faceStroke(x-13*s,0,x,5,x+17*s,10,8+b*1.6,color);
            // Closed laughing eyes catch a shorter glint at the crease.
            if(!b&&compact&&exposure>1)star(x-13*s,0,.65);
        }else if(joy||k==="wink"&&s<0){
            faceStroke(x-22,5,x,-23,x+22,5,10+b*1.6,color);
            if(!b)faceStroke(x-22,5,x,-23,x+22,5,6,cream);
        }else if(h<3)faceStroke(x-25,0,x,3,x+25,0,5+b*1.6,color);
        else if(!b){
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
                if(compact&&exposure>1)star(gaze-4,y-half*.35);
                faceOval(gaze+5,y+half*.32,min(2,half*.35),min(2,half*.35),amber);
            }
        }
        if(k!=="deadpan"&&k!=="focus")
            for(let j=0;j<3;j++){
                const u=x+s*(25+j*9);
                faceStroke(u,29,u-4,33,u-8,37,4+b*1.25,color);
            }
    }
    if(k==="worry")faceStroke(-14,42,0,26-m,14,42,5+b*1.6,color);
    else if(k==="puzzled")faceStroke(-17,41,-9,30-m,6,36,5+b*1.6,color);
    else if(k==="think")faceOval(9,37,9+b,3+m+b,color);
    else if(k==="happy")faceStroke(-18,32,0,52+m,18,32,6+b*1.6,color);
    else if(k==="deadpan"||k==="focus"||k==="smug")
        faceStroke(-12,37,0,k==="smug"?52:37+2*m,12,k==="smug"?33:37,5+b*1.6,color);
    else{
        const gape=min(13,4+m*1.6+(k==="shock"||k==="laugh"?7:0));
        const width=k==="shock"?10:k==="curious"?6:19;
        faceOval(0,38,width+2+b,gape+2+b,color);
        if(b)return;
        faceOval(0,38,width,gape,0x371111);
        faceOval(0,38+gape*.45,width*.65,gape*.47,0xff6748);
    }
}
const portrait=createPortrait({
    motion,contour:{radius:112,depth:0},
    layers:[{kind:"skin",z:5,paint}]
});
// One RGB565 transfer curve per channel. Reuse a single index-1 row
// in the stage scratch surface. No framebuffer readback or per-pixel JS.
let transfer=null,scanLevel=-1;
function scanlines(){
    if(!transfer)transfer=new Uint8Array(128);
    if(scanLevel!==exposure){
        scanLevel=exposure;
        for(let i=0;i<128;i++){
            const limit=i>=32&&i<96?63:31;
            const value=i-(i<32?0:i<96?32:96);
            const floor=i<32?8:i<96?5:1; // original dark scan colour
            const rise=max(0,(value/limit-.65)/.35);
            const dimmed=max(floor,value*(.64+.21*rise));
            transfer[i]=R(dimmed+(value-dimmed)*exposure/15);
        }
    }
    bg.fillRect(0,0,292,1,8);
    for(let y=compact?22:27;y<c.height-4;y+=4)
        c.drawIndexed(bg,6,y,0,0,292,1,transfer.buffer);
}
function draw(t,m,blink){
    advanceGlass(t);
    updateGlow(t);
    // After thinking, bring the pupils back to the user.
    if(returnAt===-2)returnAt=typeof zclawMotion!=="undefined"&&!zclawMotion?-1:t;
    const away=expression==="think"?1:returnAt<0?0:max(0,1-(t-returnAt)/.33);
    look=6*away+(1-away)*(1.2*sin(1.48*t)+gazeShift);
    portrait.draw(t,m*(.75+.45*sin(21*t)),blink);
    scanlines();
    if(compact){
        humBar(t);
        shadeCorners();
        drawGlass();
        const thinking=expression==="think";
        const n=thinking?1+Math.floor(t*5)%5:m?min(5,2+R(m)):1;
        for(let i=0;i<n;i++)rect(261+i*7,93,5,2,amber);
    }
}

export default {
    id:"avatar_denjiro",captionRim:0xffaa62,name:"でんじろう",label:"Talking...",background:crt,fallback:face,
    homeX:192,backdrop,draw,setExpression(key){
        returnAt=expression==="think"&&key!=="think"?-2:-1;
        if(key!==expression)
            flashAt=key==="shock"||key==="laugh"||key==="wink"?-2:-1;
        expression=key;
    }
};
