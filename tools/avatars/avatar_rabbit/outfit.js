// B3R1, little-endian. Allocate once per clip. Bone translations use
// sixteenths of a design pixel and rotations use 1/4096 of a radian.
export function createAvatarRabbitRig(bytes) {
    const count=22, stride=count*3, start=8+count;
    const frames=bytes[5],fps=bytes[6],v=bytes[7];
    if(bytes[0]!==66||bytes[1]!==51||bytes[2]!==82||bytes[3]!==49||
       bytes[4]!==count||!frames||!fps||v>1||bytes.length!==start+2*frames*stride)
        throw Error("Invalid B3R1 clip");
    const rows=new Float32Array(count*12);
    const data=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
    for(let i=0;i<count;i++)rows[12*i]=data.getInt8(8+i);
    function pose(ctx,t) {
        const f=Math.max(0,Math.min(t*fps,frames-1)),i=Math.floor(f);
        for(let k=0;k<2;k++){
            let at=start+2*stride*Math.min(i+k,frames-1);
            for(let j=1+3*k;j<rows.length;j+=12,at+=6){
                rows[j]=data.getInt16(at,true)/16;
                rows[j+1]=data.getInt16(at+2,true)/16;
                rows[j+2]=data.getInt16(at+4,true)/4096;
            }
        }
        ctx.poseRig(rows.buffer,f-i);
        return rows;
    }
    // Paint after the shirt and before the foreground arms.
    const blue=0x0825bd,white=0xfffefa,red=0xff535b;
    const px=[-23,23,19,-3,-26],py=[-2,2,38,48,35];
    const x=new Float32Array(5),y=new Float32Array(5);
    function draw(ctx,ox,oy,s) {
        const sx=1-.28*v;
        const p=18*12+7,pen=p+12,b=pen+12,h=b+12;
        const cx=ox+s*rows[p],cy=oy+s*rows[p+1],u=s*rows[p+2],w=s*rows[p+3];
        for(let i=0;i<5;i++){
            x[i]=cx+u*px[i]*sx-w*py[i];
            y[i]=cy+w*px[i]*sx+u*py[i];
        }
        const a=ox+s*rows[pen],d=oy+s*rows[pen+1],m=s*rows[pen+2],n=s*rows[pen+3];
        ctx.strokeQuad(a,d,a+2*m*sx+15*n,d+2*n*sx-15*m,a+4*m*sx+30*n,d+4*n*sx-30*m,11*sx*s,white);
        ctx.strokeQuad(a+4*m*sx+30*n,d+4*n*sx-30*m,a+5*m*sx+35*n,d+5*n*sx-35*m,a+6*m*sx+40*n,d+6*n*sx-40*m,11*sx*s,red);
        for(let i=1;i<4;i++)ctx.fillTriangle(x[0],y[0],x[i],y[i],x[i+1],y[i+1],blue);
        for(let i=0;i<5;i++){
            const j=(i+1)%5;
            ctx.strokeQuad(x[i],y[i],(x[i]+x[j])/2,(y[i]+y[j])/2,x[j],y[j],2*s,white);
        }
        const bx=ox+s*rows[b],by=oy+s*rows[b+1],r=s*rows[b+2],q=s*rows[b+3];
        const l=v?-60:-93,t=v?-14:1,c=v?32:-11,g=v?13:15,e=v?85:101,f=v?-7:-10;
        ctx.strokeQuad(bx+r*l-q*t,by+q*l+r*t,bx+r*c-q*g,by+q*c+r*g,bx+r*e-q*f,by+q*e+r*f,4*s,white);
        const hx=ox+s*rows[h],hy=oy+s*rows[h+1];
        ctx.fillOval(hx,hy,(15-3*v)*s,15*s,blue);
        ctx.fillOval(hx,hy,(10-2*v)*s,10*s,red);
    }
    return {pose,draw,frames,fps};
}
