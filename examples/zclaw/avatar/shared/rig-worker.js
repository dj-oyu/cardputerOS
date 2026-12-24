// Standalone CommonJS worker entry. Only the body is painted here. The
// foreground owns the background, expression, sparks and text.
const {workerData:job,sleepUntil,copy,now}=require("node:worker_threads");
const {jelly,band,fps,epoch,start,control,frames,texture,tape:input}=job;
const status=new Int32Array(control);
const tape=new Float32Array(256);
copy(input,0,tape.buffer,0,tape.byteLength);
const {sin,cos,round:R,abs,atan2,max,PI}=Math;
const scale=108/154,offset=(304-304*scale)/2,left=jelly?144:94;
const c=new OffscreenCanvas(128,54).getContext("2d");
const expression="calm",landscape=true;
const art={};
for(const key of Object.keys(texture)){
    const src=texture[key],dst=new ArrayBuffer(src.byteLength);
    copy(src,0,dst,0,src.byteLength);
    art[key]=dst;
}
function current(time,channel=0){
    const i=Math.floor(time),f=time-i,j=(i+37*channel)&255;
    return tape[j]+(tape[(j+1)&255]-tape[j])*f*f*(3-2*f);
}
const wind=current;
const face=new Float32Array(7);
let fc,fs;
function faceFrame(x,y,angle,w,h){
    face[0]=1; face[1]=x; face[2]=y; face[3]=angle; face[4]=w; face[5]=h;
    fc=cos(angle); fs=sin(angle);
}
function faceX(x,y){return face[1]+fc*face[4]*x-fs*face[5]*y}
function faceY(x,y){return face[2]+fs*face[4]*x+fc*face[5]*y}
function createRig(count){
    const rows=new Float32Array(count*12);
    function key(k,id,parent,x,y,angle=0){
        const row=id*12;
        rows[row]=parent;
        rows[row+1+k*3]=x;
        rows[row+2+k*3]=y;
        rows[row+3+k*3]=angle;
    }
    function pose(t,keys){
        const frame=t*60,base=Math.floor(frame);
        keys(0,base/60);
        keys(1,(base+1)/60);
        c.poseRig(rows.buffer,frame-base);
        return rows;
    }
    return {key,pose};
}

function createSkinGrid(key,cols,rows){
    const xy=new Int16Array(2*(cols+1)*(rows+1));
    return {
        point(i,j,x,y){
            const k=2*(j*(cols+1)+i);
            xy[k]=R(16*(offset-left+scale*faceX(x,y)));
            xy[k+1]=R(16*(scale*faceY(x,y)-54*band));
        },
        draw(){c.drawSpriteMesh(art[key],xy.buffer,cols,rows,false)}
    };
}

const rig=createRig(19),bell=createSkinGrid("dome",8,6);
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
            mesh[k]=R(16*(offset-left+scale*(x+d*dx)));
            mesh[k+1]=R(16*(scale*(y+d*dy)-54*band));
        }
    }
    c.drawSpriteMesh(art.tentacle,mesh.buffer,1,3,i%2===0);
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

const root=createRig(4),fireSkin=createSkinGrid("flame",8,10);
function flameKey(k,t){
    const lean=expression==="curious"||expression==="wink"?.17:
        expression==="puzzled"?-.16:expression==="think"?.09*sin(t*2.5):0;
    root.key(k,0,-1,158,102,lean+.055*wind(t*1.7));
    // Local offsets of the left, centre and right tongues.
    for(let i=0;i<3;i++){
        const gust=wind(t*2.1-.18*i,1),flicker=wind(t*3.8+i*.23,2+i);
        root.key(k,i+1,0,6*gust+2*flicker,(i===1?10:14)*flicker+3*gust);
    }
}
function tongues(r,t){
    const ca=r[9],sa=r[10];
    for(let j=0;j<=10;j++){
        const y=61*(j/10-.94),rise=max(0,(-y-16)/41);
        const wave=wind(t*3.7+j*.21,5)*3*rise;
        for(let i=0;i<=8;i++){
            const x=6.75*(i-4),f=Math.min(1,abs(i-4)/2.5);
            const p=i<4?19:43;
            const dx=r[31]-r[7]+(r[p]-r[31])*f;
            const dy=r[32]-r[8]+(r[p+1]-r[32])*f;
            const weight=rise*(.65+.35*rise);
            fireSkin.point(i,j,x+wave+weight*(dx*ca+dy*sa),
                y+rise*(dy*ca-dx*sa));
        }
    }
    fireSkin.draw();

}
function fireBody(t){
    const r=root.pose(t,flameKey),glow=wind(t*3.4,6);
    faceFrame((r[7]-offset)/scale,r[8]*142/108,atan2(r[10],r[9]),
        (142/108)*(1-.055*glow),(142/108)*(1+.05*glow));
    tongues(r,t);
}

// Each producer owns three slots. 0 = free, 1 = writing or held by the UI.
// Each slot holds a complete generation, its transform and the raster.
const poses=Array.from({length:3},(_,i)=>new Float32Array(frames,32*i,7));
const words=Array.from({length:3},(_,i)=>new Int32Array(frames,32*i+28,1));
while(true){
    const gen=1+Math.floor((now()-epoch)*fps/1000),k=gen%3;
    const lock=2+3*band+k;
    if(Atomics.compareExchange(status,lock,0,1)===0){
        const t=start+(gen-1)/fps;
        c.clear();
        if(jelly)jellyBody(t);else fireBody(t);
        face[6]=t;
        poses[k].set(face);
        c.commit(frames,96+k*128*54*4);
        Atomics.store(words[k],0,gen);
        Atomics.store(status,lock,0);
        Atomics.store(status,band,gen);
    }
    if(!sleepUntil(epoch+gen*1000/fps))break;
}
