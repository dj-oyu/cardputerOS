export const digits=["0e11131519110e","040c040404040e","0e11010204081f","1e01010e01011e","02060a121f0202","1f10101e01011e","0e10101e11110e","1f010204080808","0e11110e11110e","0e11110f01010e","00040400040400"];
// Browser adapter for the Companion's ShapoGFX-style drawing calls.
const {sin,cos,atan2,round:R,floor,min,max}=Math;
const css=n=>"#"+n.toString(16).padStart(6,"0");
const textures=new WeakMap();
function texture(buf){
    let pic=textures.get(buf);
    if(pic)return pic;
    const [w,h]=new Uint16Array(buf,0,2),raw=new Uint8Array(buf,4);
    pic=document.createElement("canvas");pic.width=w;pic.height=h;
    const ctx=pic.getContext("2d"),img=ctx.createImageData(w,h);
    for(let i=0;i<raw.length;i+=4){
        const a=raw[i+3];
        if(!a)continue;
        for(let j=0;j<3;j++)img.data[i+j]=raw[i+2-j]*255/a;
        img.data[i+3]=a;
    }
    ctx.putImageData(img,0,0);textures.set(buf,pic);return pic;
}
export class Surface{
    constructor(w,h){
        this.canvas=document.createElement("canvas");
        this.canvas.width=this.width=w;this.canvas.height=this.height=h;
        this.ctx=this.canvas.getContext("2d",{willReadFrequently:true});
    }
    getContext(){return this}
    clear(color){this.fillRect(0,0,this.width,this.height,color)}
    fillRect(x,y,w,h,color){
        const c=this.ctx;
        if(color===0)return c.clearRect(x,y,w,h);
        c.fillStyle=css(color);c.fillRect(x,y,w,h);
    }
    fillCircle(x,y,r,color){this.fillOval(x,y,r,r,color,0)}
    fillOval(x,y,w,h,color,shear){
        const c=this.ctx;c.save();c.transform(1,0,shear,1,x,y);
        c.fillStyle=css(color);c.beginPath();c.ellipse(0,0,w,h,0,0,Math.PI*2);c.fill();c.restore();
    }
    drawLine(x,y,u,v,color){this.strokeQuad(x,y,x,y,u,v,1,color)}
    strokeQuad(x,y,a,b,u,v,w,color){
        const c=this.ctx;c.strokeStyle=css(color);c.lineWidth=w;c.lineCap="round";
        c.beginPath();c.moveTo(x,y);c.quadraticCurveTo(a,b,u,v);c.stroke();
    }
    fillTriangle(x,y,u,v,a,b,color,alpha){
        const c=this.ctx;c.globalAlpha=alpha/255;c.fillStyle=css(color);
        c.beginPath();c.moveTo(x,y);c.lineTo(u,v);c.lineTo(a,b);c.fill();c.globalAlpha=1;
    }
    drawLabel(str,x,y,width,color,zoom){
        const c=this.ctx;c.fillStyle=css(color);c.textBaseline="middle";
        if(/^[0-9:/]+$/.test(str)){
            const z=zoom===2?2:1;
            for(let i=0;i<str.length;i++)for(let j=0;j<7;j++){
                const ch=str[i],glyph=ch==="/"? "01020204081010":digits[ch===":"?10:+ch];
                const bits=parseInt(glyph.slice(2*j,2*j+2),16);
                for(let k=0;k<5;k++)if(bits&(16>>k))
                    c.fillRect(x+i*(z===2?12:8)+k*z,y+j*z+(z===1?4:0),z,z);
            }
            return;
        }
        c.font="bold "+(zoom===2?15:11)+"px monospace";c.fillText(str,x,y+8,width);
    }
    drawImage(source,x,y,sx,sy,w,h){this.ctx.drawImage(source.canvas,sx,sy,w,h,x,y,w,h)}
    drawKeyed(source,x,y,sx,sy,w,h,alpha=255){
        this.ctx.globalAlpha=alpha/255;
        this.drawImage(source,x,y,sx,sy,w,h);this.ctx.globalAlpha=1;
    }
    drawIndexed(source,x,y,sx,sy,w,h,table,tiles){
        const src=source.ctx.getImageData(sx,sy,w,h).data;
        const img=this.ctx.getImageData(x,y,w,h),d=img.data;
        const lut=new Uint8Array(table),offset=new Uint8Array(tiles);
        for(let j=0;j<h;j++)for(let i=0;i<w;i++){
            const k=(j*w+i)*4,index=(src[k+2]>>3)-1;
            if(index<0)continue;
            const p=128*(index+offset[(j>>2)*(w>>2)+(i>>2)]);
            d[k]=lut[p+(d[k]>>3)]*8;d[k+1]=lut[p+32+(d[k+1]>>2)]*4;d[k+2]=lut[p+96+(d[k+2]>>3)]*8;
        }
        this.ctx.putImageData(img,x,y);
    }
    poseRig(buffer,f){
        const r=new Float32Array(buffer);
        for(let j=0;j<r.length;j+=12){
            const p=12*r[j],a=p<0?0:atan2(r[p+10],r[p+9]);
            const x=r[j+1]*(1-f)+r[j+4]*f,y=r[j+2]*(1-f)+r[j+5]*f;
            const angle=a+r[j+3]*(1-f)+r[j+6]*f;
            r[j+7]=(p<0?0:r[p+7])+x*cos(a)-y*sin(a);
            r[j+8]=(p<0?0:r[p+8])+x*sin(a)+y*cos(a);
            r[j+9]=cos(angle);r[j+10]=sin(angle);r[j+11]=j/12;
        }
    }
    drawSprite(buf,x,y,w,h,a){
        const c=this.ctx;c.save();c.translate(x,y);c.rotate(a);c.scale(w<0?-1:1,1);
        w=Math.abs(w);c.drawImage(texture(buf),-w/2,-h/2,w,h);c.restore();
    }
    // Rasterise the projected Q4 mesh with bilinear sampling of premultiplied BGRA.
    drawSpriteMesh(buf,xy,cols,rows,mirror){
        const grid=new Int16Array(xy),[w,h]=new Uint16Array(buf,0,2),src=new Uint8Array(buf,4);
        let left=this.width,right=0,top=this.height,bottom=0;
        for(let i=0;i<grid.length;i+=2){
            left=min(left,grid[i]>>4);top=min(top,grid[i+1]>>4);
            right=max(right,(grid[i]>>4)+1);bottom=max(bottom,(grid[i+1]>>4)+1);
        }
        const img=this.ctx.getImageData(left,top,right-left,bottom-top),dst=img.data;
        function tri(a,b,c,u,v,du,dv){
            const x=grid[a]/16,y=grid[a+1]/16,ax=grid[b]/16-x,ay=grid[b+1]/16-y,
                bx=grid[c]/16-x,by=grid[c+1]/16-y,det=ax*by-ay*bx;
            if(det<=0)return;
            const x1=x+max(0,ax,bx),y1=y+max(0,ay,by);
            for(let j=floor(y+min(0,ay,by));j<y1;j++)for(let i=floor(x+min(0,ax,bx));i<x1;i++){
                const s=((i+.5-x)*by-(j+.5-y)*bx)/det,t=((j+.5-y)*ax-(i+.5-x)*ay)/det;
                if(s<0||t<0||s+t>1)continue;
                const U=min(w-1,max(0,(mirror?1-u-s*du:u+s*du)*w-.5));
                const V=min(h-1,max(0,(v+t*dv)*h-.5));
                const fx=U-floor(U),fy=V-floor(V);
                const p=4*(floor(U)+w*floor(V)),q=U<w-1?p+4:p,step=V<h-1?w*4:0;
                const at=4*((j-top)*img.width+i-left);
                let inv;
                for(let ch=3;ch>=0;ch--){
                    const val=(src[p+ch]*(1-fx)+src[q+ch]*fx)*(1-fy)
                        +(src[p+step+ch]*(1-fx)+src[q+step+ch]*fx)*fy;
                    if(ch===3)inv=1-val/255;
                    else dst[at+2-ch]=val+inv*dst[at+2-ch];
                }
            }
        }
        const step=2*(cols+1);
        for(let j=0;j<rows;j++)for(let i=0;i<cols;i++){
            const a=j*step+2*i,b=a+step+2;
            tri(a,a+2,a+step,i/cols,j/rows,1/cols,1/rows);
            tri(b,b-2,b-step,(i+1)/cols,(j+1)/rows,-1/cols,-1/rows);
        }
        this.ctx.putImageData(img,left,top);
    }
}
