import {W,H,c,rect,line,pill,oval,text,cyan,badge} from "../shared/draw.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;

function grid(){
    c.clear(0x010f10);badge("D3",0x71ffd3);
    for(let x=0;x<=W;x+=19){
        line(x,0,152+(x-152)*.6,23,0x10352f);
        line(x,H,152+(x-152)*.6,81,0x10352f);
    }
    for(let i=1;i<=5;i++){const u=R(59*i/5);rect(0,5+i*16,u,1,0x10352f);rect(304-u,5+i*16,u,1,0x10352f)}
    text(239,9,"3D / MESH",cyan);
}
function cat(t,m){
    const yaw=sin(t*1.65)*.75,pitch=.13*cos(t*2),a=cos(yaw),b=sin(yaw),d=cos(pitch),e=sin(pitch);
    function project(x,y,z){
        const u=x*a+z*b,v=z*a-x*b,k=153/(200-v*d-y*e);
        return [152+u*k,56+(y*d-v*e)*k+2*sin(3*t)];
    }
    function edge(p,q,col){line(p[0],p[1],q[0],q[1],col)}
    let last;
    for(let i=0;i<=48;i++){
        const u=i*PI/24,p=project(89*cos(u),7,55*sin(u));
        if(last)edge(last,p,0x278577);
        last=p;
    }
    const green=0x66ffd3;
    let prev;
    for(let j=0;j<=8;j++){
        const ang=PI*j/4,u=cos(ang),v=sin(ang);
        const ring=[project(39*u,30*v,-20),project(55*u,41*v,0),project(39*u,30*v,25)];
        if(prev)for(let i=0;i<3;i++){
            edge(prev[i],ring[i],i===2?green:0x318a77);
            if(i<2){edge(prev[i],ring[i+1],0x286654);edge(ring[i],ring[i+1],green)}
        }
        prev=ring;
    }
    for(const s of [-1,1]){
        const tip=project(48*s,-54+4*sin(t*4+s),6);
        for(const p of [[14*s,-35,8],[48*s,-14,7],[32*s,-22,24]]) edge(tip,project(...p),green);
        const [x,y]=project(16*s,-4,35);
        pill(x-3,y-6,7,t%3<.15?3:14,2,green);
        for(let i=0;i<3;i++)edge(project(s*27,9+i*3,31),project(s*60,3+i*12,29),green);
    }
    const [x,y]=project(0,10,38);
    oval(x,y,5,m,green);
}


export default {
    id:"D3",label:"Wireframe / software preview",background:grid,fallback:cat
};
