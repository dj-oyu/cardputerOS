// Run after head_capture.py. Offline orthographic proxy, in avatar_sora canvas units.
import {readFileSync,writeFileSync} from "node:fs";
import {spawn} from "node:child_process";
import {once} from "node:events";
import {strict as assert} from "node:assert";
const out=(process.argv[2]||"build/avatars")+"/", src=readFileSync(out+"head.rgb565");
const skin=readFileSync(out+"skin.rgb565");
const metrics=["frame,time,yaw_deg,avatar_sora_right,proxy_right,delta_px,neck_top_uncovered_px"];
const {sin,cos,sqrt,abs,min,max,round,PI}=Math;
const S=3,W=480,H=462,Y=57,pitch=W*3,N=W*H;
const pixels=Buffer.alloc(pitch*576*3),zbuf=new Float32Array(N);
const base=new Uint32Array(N),surface=new Uint32Array(N),ids=new Uint8Array(N);
const aqua=0x5afce5,gold=0xffbc38,red=0xff516f;
function mix(a,b,f){
    const t=1-f;
    return (round((a>>16)*t+(b>>16)*f)<<16)|(round((a>>8&255)*t+(b>>8&255)*f)<<8)|round((a&255)*t+(b&255)*f);
}
function put(x,y,c){
    const k=3*(y*pitch+x);
    pixels[k]=c>>16;pixels[k+1]=c>>8;pixels[k+2]=c;
}
function segment(panel,a,b,c,width=1){
    const dx=b[0]-a[0],dy=b[1]-a[1],steps=max(1,Math.ceil(Math.hypot(dx,dy)));
    for(let i=0;i<=steps;i++){
        const x=round(a[0]+dx*i/steps),y=round(a[1]+dy*i/steps);
        for(let j=-width;j<=width;j++)for(let k=-width;k<=width;k++)
            if(x+j>=0&&x+j<W&&y+k>=0&&y+k<H)put(x+j+panel*W,Y+y+k,c);
    }
}
function ring(panel,[x,y],r,c){
    for(let i=0;i<32;i++){
        const a=i*PI/16,b=a+PI/16;
        segment(panel,[x+r*cos(a),y+r*sin(a)],[x+r*cos(b),y+r*sin(b)],c);
    }
}
// Use camera-space depth for occlusion. Vertex 3 holds a diffuse light level.
function triangle(a,b,c,color,id){
    const dx=b[0]-a[0],dy=b[1]-a[1],ex=c[0]-a[0],ey=c[1]-a[1],det=dx*ey-dy*ex;
    if(abs(det)<.0001)return;
    const x0=max(0,Math.floor(min(a[0],b[0],c[0]))),x1=min(W,max(a[0],b[0],c[0]));
    const y0=max(0,Math.floor(min(a[1],b[1],c[1]))),y1=min(H,max(a[1],b[1],c[1]));
    for(let y=y0;y<y1;y++)for(let x=x0;x<x1;x++){
        const px=x+.5-a[0],py=y+.5-a[1],u=(px*ey-py*ex)/det,v=(py*dx-px*dy)/det,w=1-u-v;
        if(u<0||v<0||w<0)continue;
        const k=y*W+x,z=w*a[2]+u*b[2]+v*c[2];
        if(z<=zbuf[k])continue;
        zbuf[k]=z;ids[k]=id;
        surface[k]=mix(0x0b1c38,color,min(1,w*a[3]+u*b[3]+v*c[3]));
    }
}
function mesh(cols,rows,point,color,id){
    let prev=[];
    for(let j=0;j<=rows;j++){
        const row=[];
        for(let i=0;i<=cols;i++){
            row.push(point(i/cols,j/rows));
            if(i&&j){
                triangle(prev[i-1],prev[i],row[i],color,id);
                triangle(prev[i-1],row[i],row[i-1],color,id);
            }
        }
        prev=row;
    }
}
// Horizontal sections: height, half-width, front and rear Z.
const sections=[[-58,1,0,-2],[-55,19,15,-20],[-46,34,27,-34],[-32,43,34,-42],
    [-15,46,38,-45],[0,46,38,-43],[10,44,38,-39],[18,42,37,-32],
    [26,38,35,-23],[32,32,34,-14],[37,23,32,-4],[41,14,29,6],[44,6,26,15],[45,1,23,20]];
function frame(n){
    const t=n/20,yaw=.445*sin(1.48*t),nod=.165*cos(2.13*t),roll=.22*sin(1.48*t-.3);
    const sy=sin(yaw),cy=cos(yaw),sn=sin(nod),cn=cos(nod),sr=sin(roll),cr=cos(roll);
    const hx=218+3*sin(t*1.48),breath=1.6*sin(t*2.55),hy=73+breath;
    function rotate(x,y,z){
        const u=x*cy+z*sy,d=z*cy-x*sy,v=y*cn-d*sn;
        return [u*cr-v*sr,u*sr+v*cr,d*cn+y*sn];
    }
    function project(x,y,z){
        const p=rotate(x,y,z);
        return [(hx+p[0]-138)*S,(hy+p[1])*S,p[2]];
    }
    function vertex(x,y,z,nx,ny,nz){
        const p=project(x,y,z),l=rotate(nx,ny,nz);
        p.push(.32+.65*max(0,(-.42*l[0]-.56*l[1]+.71*l[2])/Math.hypot(...l)));
        return p;
    }
    zbuf.fill(-1000);ids.fill(0);surface.fill(0x122538);
    // A continuous neck attached to the torso, with a socket under the jaw.
    mesh(64,14,(u,v)=>{
        const a=2*PI*u,r=11+26*v**5;
        return [(hx+(219-hx)*v+r*sin(a)-138)*S,(hy+10+(151-hy)*v)*S,
            -4+r*.78*cos(a),(.42+.34*cos(a)-.15*sin(a))*(.5+.5*v)];
    },0xa2d8f2,2);
    mesh(96,sections.length-1,(u,v)=>{
        const j=round(v*(sections.length-1)),[y,r,f,b]=sections[j],a=2*PI*u;
        const lo=sections[max(0,j-1)],hi=sections[min(sections.length-1,j+1)];
        const dr=(hi[1]-lo[1])/(hi[0]-lo[0]);
        const df=(hi[2]-lo[2])/(hi[0]-lo[0]);
        return vertex(r*sin(a),y,(f+b+(f-b)*cos(a))/2,sin(a),-dr*sin(a)**2-df*cos(a)**2,cos(a));
    },0xc8e6ff,1);
    function ball(x,y,z,rx,ry,rz,color,id){
        mesh(40,20,(u,v)=>{
            const a=u*PI*2,b=(v-.5)*PI,i=sin(a)*cos(b),j=sin(b),k=cos(a)*cos(b);
            return vertex(x+rx*i,y+ry*j,z+rz*k,i/rx,j/ry,k/rz);
        },color,id);
    }
    const open=1-min(1,max(0,1.36-abs(t%3.17-1.32)/.125));
    for(const s of [-1,1]){
        ball(s*45,1,0,5,10,6,0x83b8db,3);
        ball(s*24,5,28,12,max(.65,10*open),11,0xf6ffff,4);
        if(open>.1){
            ball(s*22,5,38,5.5,7*open,1.7,0x198ca6,5);
            ball(s*22,5,39.5,2.7,4*open,.7,0x132c4d,5);
            ball(s*22-1.4,5-2*open,40,1,open,.55,0xffffff,5);
        }
    }
    ball(0,14,37,3,4,4,0xe2f4ff,6);
    ball(0,26,35,7,1.1,1.5,0x2b6381,7);
    function mask(x,y){
        const k=n*320*170+(8+Math.floor(y/S))*320+146+Math.floor(x/S);
        return skin.readUInt16LE(k*2)!==0;
    }
    let actual=0,proxy=0;
    for(let y=0;y<H;y++)for(let x=0;x<W;x++){
        const k=y*W+x,idx=n*320*170+(8+Math.floor(y/S))*320+146+Math.floor(x/S);
        const q=src.readUInt16LE(idx*2);
        base[k]=((q>>11)*255/31<<16)|(((q>>5&63)*255/63)<<8)|round((q&31)*255/31);
        const id=ids[k],edge=id&&[1,-1,W,-W].some(d=>ids[k+d]!==id);
        const grid=!(x%48&&y%48);
        put(x,y+Y,base[k]);
        put(W+x,y+Y,id?surface[k]:grid?0x1d374c:0x112537);
        let col=mix(base[k],0x071121,.22);
        const inside=mask(x,y);
        if(id===1&&!inside&&y>135&&y<340&&x>230){
            col=mix(col,0xff9543,(x+y)%12<4?.62:.18);
            if(!edge)put(W+x,y+Y,mix(surface[k],0xff9543,.55));
        }
        if(y===round((hy+4)*S)){
            if(inside)actual=x;
            if(id===1)proxy=x;
        }
        if(edge&&id!==5)col=aqua;
        else if(id)col=mix(col,surface[k],.15);
        if(inside&&(!mask(x-1,y)||!mask(x+1,y)||!mask(x,y+1)||!mask(x,y-1)))col=gold;
        put(2*W+x,y+Y,col);
    }
    // Cyan rings: proxy eye centres. Gold crosses: avatar_sora eye texture anchors.
    for(const s of [-1,1]){
        const p=project(s*24,5,32+36*(sqrt(1-.4**2)-1)+4*open),q=project(s*24,5,39);
        const [x,y]=p;
        ring(2,q,9,aqua);
        segment(2,[x-6,y],[x+6,y],gold);
        segment(2,[x,y-6],[x,y+6],gold);
    }
    // Top opaque span on jacket.spr is x=69..89, y=5 in a 156x126 layer.
    function collar(x){
        const a=.01*sin(2*t),dx=(x/156-.5)*148,dy=(5/126-.07)*115;
        return [S*(219-138+dx*cos(a)-dy*sin(a)),S*(109+.45*breath+dx*sin(a)+dy*cos(a))];
    }
    segment(2,collar(69),collar(90),red);
    for(const x of [69,90])ring(2,collar(x),4,red);
    let exposed=0;
    for(let j=0;j<20;j++){
        const p=collar(69+(j+.5)*21/20);
        if(!mask(...p))exposed++;
    }
    metrics.push([n,t,(yaw*180/PI).toFixed(2),(actual/S+138).toFixed(2),
        (proxy/S+138).toFixed(2),((proxy-actual)/S).toFixed(2),exposed].join(","));
    for(let i=0;i<3;i++){
        const x0=W*i+20;
        segment(i,[20,4],[W-20,4],i===0?gold:aqua,1);
        for(let x=x0;x<x0+440;x++)put(x,535,x<x0+440*n/179?0x53cdbf:0x263b4c);
    }
}
assert.equal(src.length,180*320*170*2);
assert.equal(src.length,skin.length);
const captions=[[20,17,"01   avatar_sora   /   QEMU"],[500,17,"02   3D   /   EAR PIVOT"],[980,17,"03   OVERLAY"],
    [20,546,"20 FPS    /    9.0 S"],[500,546,"ORANGE   /   BEYOND FACE LAYER","ffad64"],
    [980,546,"+ avatar_sora SKIN", "ffbc38"],[1110,546,"O PROXY","5afce5"],[1230,546,"- NECK TOP","ff516f"]];
const font=process.platform==="win32"?"fontfile='C\\:/Windows/Fonts/consolab.ttf'":"font=monospace";
const vf=captions.map(([x,y,text,color])=>"drawtext="+font+":fontsize="+(y<50?22:17)+":fontcolor=0x"+(color||"e7f3ff")+":x="+x+":y="+y+":text='"+text+"'").join(",");
const enc=spawn("ffmpeg",["-loglevel","error","-y","-f","rawvideo","-pixel_format","rgb24","-video_size","1440x576","-framerate","20","-i","-","-vf",vf,"-pix_fmt","yuv420p","-crf","14","-movflags","+faststart",out+"avatar_sora-head.mp4"],{stdio:["pipe","inherit","inherit"]});
const done=once(enc,"exit");
for(let i=0;i<180;i++){
    pixels.fill(0);
    frame(i);
    if(!enc.stdin.write(pixels))await once(enc.stdin,"drain");
}
enc.stdin.end();
assert.equal((await done)[0],0);
writeFileSync(out+"avatar_sora-head.csv",metrics.join("\n")+"\n");
