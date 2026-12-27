import {period} from "../shared/clock.js";
import {W,c,cache,bg,target,rect,line,pill,oval,text,cyan} from "../shared/draw.js";
const {sin,cos,round:R,max,PI}=Math;

let expression="calm",cachedHeight=0,cachedLight=-1;
const base=[0x102841,0x09213a,0x23162f,0x010f10];
const gridInk=[0x23516a,0x174761,0x492644,0x10352f];
const rim=[0xb6efff,0x84f9ff,0xffb88d,0x66ffd3],keyLight=[7,6,5,2];
function grid(chat=false){
    const x=chat?206:152,h=chat?108:104;
    const color=gridInk[period];
    c.clear(base[period]);
    for(let i=0;i<=W;i+=19){
        line(i,0,x+(i-x)*.55,23,color);
        line(i,h,x+(i-x)*.55,h-23,color);
    }
    for(let i=1;i<=5;i++){
        const u=R(59*i/5);
        rect(0,5+i*16,u,1,color);
        rect(W-u,5+i*16,u,1,color);
    }
    if(!chat){text(239,9,"3D / MESH",cyan)}
}
// Only the live chat owns the TinyGL context. The desktop study and
// installations without the mesh pack keep the Canvas fallback.
const masks={curious:1,think:1,wink:1,focus:2,shock:2,smug:5,deadpan:5,puzzled:9,worry:9};
let mask=0,stage=0,epoch=0,native=false;
function exchange(busy,answer){
    const next=busy?1:answer?2:0;
    if(stage!==next){stage=next;epoch=-1}
}
// The fan crosses the face in screen space. Swap meshes behind the centre fold.
let shown=-1,requested=-1,cover=-1;
function fan(ctx,u){
    const a=(u-.5)*4.7-1.04;
    let x=206+R(131*sin(a)),y=118-R(131*cos(a));
    for(let i=1;i<=16;i++){
        const b=a+i*.13,nx=206+R(131*sin(b)),ny=118-R(131*cos(b));
        ctx.fillTriangle(206,118,x,y,nx,ny,i%2?0x841931:0xaf2438);
        ctx.drawLine(206,118,x,y,0x55182a);
        ctx.drawLine(x,y,nx,ny,0xffce74);
        ctx.drawLine(206+R(107*sin(b-.13)),118-R(107*cos(b-.13)),
                     206+R(107*sin(b)),118-R(107*cos(b)),0xe6a859);
        x=nx;y=ny;
    }
}
function backdrop(ctx,t){
    if(epoch<0)epoch=t;
    const age=t-epoch;
    const next=stage?1:mask;
    if(shown<0 || globalThis.zclawMotion===false)shown=next;
    if(requested!==next){
        requested=next;
        cover=next===shown?-1:t;
    }
    const u=cover<0?1:(t-cover)/.52;
    if(u>=.5)shown=next;
    const skin=shown;
    const yaw=.48*sin(t*1.32);
    native=ctx.height===108 && globalThis.zclawCatFrame?.(skin,t,yaw,stage,age);
    if(native){if(u>=0&&u<1)fan(ctx,u);return}
    if(cachedHeight!==ctx.height||cachedLight!==period){
        cachedLight=period;
        cachedHeight=ctx.height;
        target(bg);grid(ctx.height===108);target(ctx);
    }
    ctx.drawImage(cache,0,0,0,0,W,ctx.height);
}

// Reuse the projected vertices. The same camera moves all wire, eyes,
// whiskers and ear tips. No temporary vectors or trig per edge.
const shell=new Float32Array(24*3),orbit=new Float32Array(48*3);
for(let i=0;i<8;i++){
    const u=cos(i*PI/4),v=sin(i*PI/4);
    for(let j=0;j<3;j++){
        const k=(j*8+i)*3;
        shell[k]=u*(j===1?55:39);
        shell[k+1]=v*(j===1?41:30);
        shell[k+2]=j===0?-20:j===1?0:25;
    }
}
for(let i=0;i<48;i++){
    orbit[3*i]=89*cos(i*PI/24);
    orbit[3*i+1]=7;
    orbit[3*i+2]=55*sin(i*PI/24);
}
const px=new Float32Array(48),py=new Float32Array(48);
let ox,oy,a,b,d,e,cr,sr,lens;
function project(i,x,y,z){
    const u=x*a+z*b,v=z*a-x*b,w=y*d-v*e;
    const k=lens/(200-v*d-y*e);
    px[i]=ox+(u*cr-w*sr)*k;
    py[i]=oy+(u*sr+w*cr)*k;
}
function vertexBuffer(points){
    for(let i=0;i<points.length;i+=3)
        project(i/3,points[i],points[i+1],points[i+2]);
}
function edge(i,j,color){line(px[i],py[i],px[j],py[j],color)}
function cat(t,m,blink=0){
    if(native)return;
    const chat=c.height===108,face=expression,thinking=face==="think";
    const shock=face==="shock";
    const worried=face==="worry"||face==="puzzled",focus=face==="focus";
    const yaw=sin(t*(thinking?2:1.32))*(focus?.14:thinking?.59:.41);
    const pitch=.08*cos(t*2)+(thinking?.12:worried?-.075:0);
    const roll=face==="curious"||face==="wink"?.17:face==="puzzled"?-.15:0;
    a=cos(yaw);b=sin(yaw);d=cos(pitch);e=sin(pitch);cr=cos(roll);sr=sin(roll);
    // Reserve the top 22 rows for the live clock and status, even on a tilt.
    lens=chat?136:153;
    ox=chat?206:152;oy=(chat?66:56)+1.5*sin(t*3);
    const accent=worried?0xffac83:shock?0xffdc88:rim[period];
    // Occlude the orbit against the moving face, even when the head turns.
    project(0,0,0,35);
    const faceX=px[0],faceY=py[0];
    vertexBuffer(orbit);
    const sweep=Math.floor(t*26)%48;
    for(let i=0;i<48;i++){
        const dx=px[i]-faceX,dy=py[i]-faceY;
        if(dx*dx+dy*dy<28*28)continue;
        edge(i,(i+1)%48,thinking&&(sweep-i+48)%48<6?0xecffbe:0x278577);
    }
    vertexBuffer(shell);
    for(let j=0;j<3;j++)for(let i=0;i<8;i++){
        const p=j*8+i,q=j*8+(i+1)%8;
        // Sun moves from the upper right to overhead to the left.
        const bright=j===2&&i===keyLight[period]&&!worried;
        edge(p,q,bright?0xfff7cf:j===2?accent:j===1?0x42bba6:0x1c504b);
        if(j<2){edge(p,q+8,0x245c52);edge(p,p+8,j?accent:0x318a77)}
    }
    for(let s=-1;s<=1;s+=2){
        const flick=s>0&&(m||face==="curious")?5:0;
        project(24,(48-flick)*s,(chat?-48:-54)+(worried?10:0)+flick+3*sin(t*4+s),6+flick);
        project(25,14*s,-35,8);project(26,48*s,-14,7);project(27,32*s,-22,24);
        edge(24,25,accent);edge(24,26,accent);edge(24,27,accent);
        for(let i=0;i<3;i++){
            project(24,s*27,9+i*3,31);project(25,s*60,3+i*12,29);
            edge(24,25,accent);
        }
    }
    catFace(face,m,blink,accent);
}

// Keep the facial cues legible with a stationary camera and a single wire colour.
function catFace(face,m,blink,accent){
    const thinking=face==="think",happy=face==="happy",laugh=face==="laugh";
    for(let s=-1;s<=1;s+=2){
        project(24,16*s,-4,35);
        const x=px[24],y=py[24];
        if(happy||laugh||face==="wink"&&s<0){
            c.strokeQuad(x-6,y+2,x,y-(laugh?13:9),x+6,y+2,2.5,accent);
            if(laugh)line(x+5*s,y+1,x+8*s,y-2,accent);
        }else{
            const h=R((face==="shock"?15:face==="deadpan"||face==="smug"?4:
                face==="puzzled"?6:thinking?7:11)*(1-blink));
            if(h<5)rect(x-4,y,9,2,accent);
            else pill(x-3+(thinking?2:0),y-h/2-(thinking?2:0),7,h,2,accent);
            if(face==="worry"||face==="focus"){
                const tilt=face==="focus"?3:-3;
                line(x-5*s,y-10+tilt,x+5*s,y-10-tilt,accent);
            }else if(face==="puzzled"){
                line(x-5*s,y-4,x+5*s,y-2,accent);
                line(x-5*s,y-10,x+5*s,y-7,accent);
            }else if(face==="curious"||face==="shock"){
                c.strokeQuad(x-5,y-10,x,y-(face==="shock"?18:s>0?17:11),x+5,y-10,2,accent);
            }else if(thinking){
                line(x-5*s,y-(s>0?7:12),x+5*s,y-11,accent);
            }else if(face==="smug"){
                c.strokeQuad(x-5*s,y-6,x,y-(s>0?14:7),x+5*s,y-10,2,accent);
            }
        }
    }
    project(24,0,10,38);
    const x=px[24],y=py[24];
    if(face==="puzzled"){
        const h=m?4:3;
        c.fillTriangle(R(x),R(y-h),R(x-5),R(y+h),R(x+5),R(y+h),accent);
    }else if(face==="shock"||laugh||m){
        oval(x,y,laugh?7:face==="shock"?4:5,max(1,face==="shock"?5:laugh?4:R(m)),accent);
    }else if(face==="deadpan"||face==="focus")rect(x-4,y,9,2,accent);
    else if(face==="smug")c.strokeQuad(x-6,y,x+2,y+6,x+6,y-4,2,accent);
    else if(thinking)c.strokeQuad(x-5,y+2,x-2,y-3,x+3,y,2,accent);
    else if(face==="curious")oval(x,y,2,2,accent);
    else c.strokeQuad(x-5,y,x,y+(face==="worry"?-6:happy?7:4),x+5,y,2,accent);
}

export default {
    id:"avatar_cat",captionRim:0x5eeac2,name:"電脳猫",homeX:8,restMouth:0,label:"TinyGL / V3D",
    exchange,background:grid,fallback:cat,backdrop,draw:cat,
    // The expression timer ends the gesture. Only an explicit cue selects a mask.
    clearExpression(){expression="calm"},
    setExpression(key){
        expression=key;
        mask=masks[key]??0;
    }
};
