// bake.py supplies the local vector paths, already grouped by attachment.
export function createB3Rig(bytes) {
    const count=18,start=26,slide=bytes[3]===51,stride=slide?117:116,frames=bytes[5],fps=bytes[6];
    if(bytes[0]!==66||bytes[1]!==51||bytes[2]!==82||(bytes[3]!==50&&!slide)||
       bytes[4]!==count||!frames||!fps||bytes.length!==start+frames*stride)
        throw Error("Invalid B3 clip");
    const data=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
    const rows=new Float32Array(count*12),depth=new Float32Array(2);
    for(let i=0;i<count;i++)rows[12*i]=data.getInt8(8+i);
    let dx,dy,angle,buckle=0;
    function sample(a,b,t){return data.getInt16(a,true)*(1-t)+data.getInt16(b,true)*t}
    function pose(ctx,time) {
        const f=Math.max(0,Math.min(time*fps,frames-1)),i=Math.floor(f),t=f-i;
        const a=start+stride*i,b=start+stride*Math.min(i+1,frames-1);
        for(let k=0;k<2;k++){
            let at=k?b:a;
            for(let j=1+3*k;j<rows.length;j+=12,at+=6){
                rows[j]=data.getInt16(at,true)/16;
                rows[j+1]=data.getInt16(at+2,true)/16;
                rows[j+2]=data.getInt16(at+4,true)/4096;
            }
        }
        ctx.poseRig(rows.buffer,t);
        if(slide)buckle=(data.getInt8(a+116)*(1-t)+data.getInt8(b+116)*t)/2;
        dx=sample(a+108,b+108,t)/16;
        dy=sample(a+110,b+110,t)/16;
        angle=sample(a+112,b+112,t)/4096;
        for(let j=0;j<2;j++)depth[j]=(bytes[a+114+j]*(1-t)+bytes[b+114+j]*t)/255;
        return rows;
    }
    let size=0;
    for(const group of paths)for(const path of group)size=Math.max(size,path[5].length);
    const xy=new Float32Array(size);
    function paint(ctx,group,x,y,u,v,s,length=0,bend=0){
        for(let p=0;p<group.length;p++){
            const path=group[p],points=path[5],n=points.length;
            if(n===4 && path[0]>=0){
                const r=points[2],h=points[3],ry=Math.sqrt(v*v*r*r+u*u*h*h);
                const cx=points[0]+(group===paths[1]?buckle:0);
                ctx.fillOval(x+u*cx-v*points[1],y+v*cx+u*points[1],
                             s*s*r*h/ry,ry,path[0],u*v*(r*r-h*h)/(ry*ry));
                continue;
            }
            for(let i=0;i<n;i+=2){
                let a=points[i],b=points[i+1];
                if(path.length>6){
                    a+=length*path[6][i]+bend*path[7][i];
                    b+=length*path[6][i+1]+bend*path[7][i+1];
                }
                xy[i]=x+u*a-v*b;
                xy[i+1]=y+v*a+u*b;
            }
            const first=path[4]?4:2;
            if(path[1]>=0){
                const width=path[2]*s;
                if(path[4])ctx.strokeQuad(xy[0],xy[1],xy[2],xy[3],xy[4],xy[5],width,path[1]);
                for(let i=path[4]?4:0;i<n-(path[3]?0:2);i+=2){
                    const j=(i+2)%n;
                    ctx.strokeQuad(xy[i],xy[i+1],(xy[i]+xy[j])/2,(xy[i+1]+xy[j+1])/2,
                                   xy[j],xy[j+1],width,path[1]);
                }
            }
            if(path[0]<0)continue;
            // Fill the curved opening with two chords through its midpoint.
            if(path[4])ctx.fillTriangle(xy[0],xy[1],(xy[0]+2*xy[2]+xy[4])/4,
                (xy[1]+2*xy[3]+xy[5])/4,xy[4],xy[5],path[0]);
            for(let i=first;i<n-2;i+=2)
                ctx.fillTriangle(xy[0],xy[1],xy[i],xy[i+1],xy[i+2],xy[i+3],path[0]);
        }
    }
    function draw(ctx,ox,oy,s){
        const p=15*12+7,h=13*12+7;
        const u=rows[p+2]*s,v=rows[p+3]*s,c=Math.cos(angle),d=Math.sin(angle);
        paint(ctx,paths[0],ox+rows[p]*s+u*dx-v*dy,oy+rows[p+1]*s+v*dx+u*dy,
              u*c-v*d,u*d+v*c,s);
        paint(ctx,paths[1],ox+rows[h]*s,oy+rows[h+1]*s,rows[h+2]*s,rows[h+3]*s,s);
    }
    function arm(ctx,ox,oy,s,j){
        const k=(3+j)*12+7,m=k+24,a=rows[m]-rows[k],b=rows[m+1]-rows[k+1];
        const length=Math.sqrt(a*a+b*b);
        if(length<.001)return;
        const x=ox+rows[k]*s,y=oy+rows[k+1]*s;
        ctx.strokeQuad(x,y,x+a*s*.5,y+b*s*.5,x+a*s,y+b*s,58*s,0x0825bd);
        paint(ctx,paths[2],x,y,s*a/length,s*b/length,s,length,depth[j]);
        ctx.fillOval(x+a*s,y+b*s,20*s,20*s,0xfffefa);
    }
    return {pose,draw,arm,frames,fps};
}
