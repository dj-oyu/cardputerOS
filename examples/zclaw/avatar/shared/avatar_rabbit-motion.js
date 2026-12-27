// Playback shared by the avatar_rabbit avatar and the outfit study.
export function decodeMotion(bytes,attachment) {
    const parts=bytes[3]===53,compact=parts||bytes[3]===52;
    const count=parts?12:compact?15:18,start=8+count+(compact?1:0);
    const slide=compact?bytes[start-1]:Number(bytes[3]===51),tail=parts?68:compact?70:108;
    const stride=tail+8+slide,frames=bytes[5],fps=bytes[6];
    if(bytes[0]!==66||bytes[1]!==51||bytes[2]!==82||(!compact&&bytes[3]!==50&&!slide)||
       slide>1||bytes[4]!==count||!frames||!fps||bytes.length!==start+frames*stride)
        throw Error("Invalid avatar_rabbit clip");
    const first=compact?3:0;
    const data=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
    const rows=new Float32Array(count*12),depth=new Float32Array(2);
    for(let i=0;i<count;i++)rows[12*i]=data.getInt8(8+i);
    let dx,dy,angle,buckle=0;
    function sample(a,b,t){return data.getInt16(a,true)*(1-t)+data.getInt16(b,true)*t}
    function triples(at,j,end){
        for(;j<end;j+=12,at+=6){
            rows[j]=data.getInt16(at,true)/16;
            rows[j+1]=data.getInt16(at+2,true)/16;
            rows[j+2]=data.getInt16(at+4,true)/4096;
        }
        return at;
    }
    // Reuse the same output object. Compute only when drawing the head.
    const head=parts?{glassesX:0,glassesY:0,leftU:0,leftV:0,rightU:0,rightV:0}:null;
    let word0=0,word1=0,phase=0;
    function headParts(){
        const at=8*12+7,u=rows[at+2],v=rows[at+3];
        const y=((word0<<22>>22)*(1-phase)+(word1<<22>>22)*phase)/16;
        const left=((word0<<11>>21)*(1-phase)+(word1<<11>>21)*phase)/4096;
        const right=((word0>>21)*(1-phase)+(word1>>21)*phase)/4096;
        head.glassesX=rows[at]-y*v;
        head.glassesY=rows[at+1]+y*u;
        const c=Math.cos(left),s=Math.sin(left),a=Math.cos(right),b=Math.sin(right);
        head.leftU=u*c-v*s; head.leftV=v*c+u*s;
        head.rightU=u*a-v*b; head.rightV=v*a+u*b;
        return head;
    }
    function pose(ctx,time) {
        const f=Math.max(0,Math.min(time*fps,frames-1)),i=Math.floor(f),t=f-i;
        const a=start+stride*i,b=start+stride*Math.min(i+1,frames-1);
        for(let k=0;k<2;k++){
            let at=k?b:a;
            const base=1+3*k;
            if(compact){
                // Four translation-only joints, then five complete transforms.
                for(let j=base;j<48;j+=12,at+=4){
                    rows[j]=data.getInt16(at,true)/16;
                    rows[j+1]=data.getInt16(at+2,true)/16;
                }
                at=triples(at,base+4*12,9*12);
                if(parts){
                    triples(at,base+9*12,12*12);
                    continue;
                }
                rows[base+9*12+1]=data.getInt16(at,true)/16; // glasses Y
                at=triples(at+2,base+10*12,13*12); // hip, lumbar, ribs
                rows[base+13*12+2]=data.getInt16(at,true)/4096; // ears
                rows[base+14*12+2]=data.getInt16(at+2,true)/4096;
            }else triples(at,base,rows.length);
        }
        ctx.poseRig(rows.buffer,t);
        if(parts){
            word0=data.getInt32(a+64,true);
            word1=data.getInt32(b+64,true);
            phase=t;
        }
        if(!attachment)return rows;
        const u=a+tail,v=b+tail;
        if(slide)buckle=(data.getInt8(u+8)*(1-t)+data.getInt8(v+8)*t)/2;
        dx=sample(u,v,t)/16;
        dy=sample(u+2,v+2,t)/16;
        angle=sample(u+4,v+4,t)/4096;
        for(let j=0;j<2;j++)depth[j]=(bytes[u+6+j]*(1-t)+bytes[v+6+j]*t)/255;
        attachment(dx,dy,angle,buckle,depth);
        return rows;
    }
    return {pose,frames,fps,headParts:parts?headParts:null,rows,first,parts};
}
