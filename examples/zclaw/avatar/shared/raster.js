import {rect,mixRGB} from "./draw.js";
const {sin,sqrt,floor,ceil}=Math;

// A horizontal displacement, shared by both ends of a scanline.
export function rasterOffset(y,t,envelope){
    const phase=y*.53+3.9*t+.48*sin(t*1.53);
    return envelope*(.8*sin(phase)+.2*sin(y*.91-2.65*t));
}

// Antialias only the two edge pixels against the local background.
function span(cx,y,half,color,sky){
    const lo=cx-half,hi=cx+half,a=ceil(lo),b=floor(hi);
    rect(a,y,b-a+1,1,color);
    rect(a-1,y,1,1,mixRGB(sky,color,a-lo));
    rect(b+1,y,1,1,mixRGB(sky,color,hi-b));
}

// Cache shape and gradient when the sky changes. Redraw only the moving rows.
export function createSunset(){
    const r=19,half=new Float32Array(39),fill=new Uint32Array(39),rim=new Uint32Array(39);
    function prepare(cx,cy,height){
        for(let y=-r;y<=r;y++){
            const j=y+r,q=j/(2*r),h=(cy+y)/height;
            half[j]=sqrt(19.45**2-y*y)-.5;
            fill[j]=q<.56?mixRGB(0xffffed,0xfff4c2,q/.56):
                mixRGB(0xfff4c2,0xffad69,((q-.56)/.44)**1.65);
            const sky=h<.6?mixRGB(0x365da6,0xffa19c,h/.6):mixRGB(0xffa19c,0xffecad,Math.min(1,(h-.6)/.26));
            rim[j]=mixRGB(sky,0xffda95,12/17);
            if(y<-5)span(cx,cy+y,half[j],fill[j],rim[j]);
        }
    }
    function draw(cx,cy,t,amplitude){
        for(let y=-5;y<=r;y++){
            const j=y+r,dx=rasterOffset(y,t,amplitude*(y+5)/24);
            span(cx+dx,cy+y,half[j],fill[j],rim[j]);
        }
    }
    return {prepare,draw};
}
