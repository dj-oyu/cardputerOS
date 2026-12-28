const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;
const W=304,H=104;
let c,cache,bg;
// Only two offscreen slots. City and camp rebuild this texture on bind.
let auxiliary;
export function stageAtlas(){
    return auxiliary??(auxiliary=new OffscreenCanvas(W,170));
}
export function initStage(){
    cache=new OffscreenCanvas(W,170); // Rows 154..169 are scratch for clipped chat glyphs.
    bg=cache.getContext("2d");
}
function target(ctx){c=ctx}

function rect(x,y,w,h,col){c.fillRect(R(x),R(y),R(w),R(h),col)}
function dot(x,y,r,col){c.fillCircle(R(x),R(y),R(r),col)}
function line(x,y,u,v,col){c.drawLine(R(x),R(y),R(u),R(v),col)}
function pill(x,y,w,h,r,col){
    rect(x+r,y,w-2*r,h,col); rect(x,y+r,w,h-2*r,col);
    for(let i=0;i<4;i++) dot(x+(i&1?w-r-1:r),y+(i&2?h-r-1:r),r,col);
}
function oval(x,y,w,h,col){
    for(let i=-h;i<=h;i++){
        const dx=R(w*sqrt(1-i*i/(h*h)));
        rect(x-dx,y+i,2*dx+1,1,col);
    }
}
function spark(x,y,r,col){
    line(x-r,y,x+r,y,col);line(x,y-r,x,y+r,col);
    if(r>2) rect(x-1,y-1,3,3,col);
}
const letters={
    0:[14,17,19,21,25,17,14],5:[31,16,30,1,1,17,14],6:[6,8,16,30,17,17,14],
    7:[31,1,2,4,8,8,8],8:[14,17,17,14,17,17,14],9:[14,17,17,15,1,2,12],
    '*':[0,21,14,31,14,21,0],'-':[0,0,0,31,0,0,0],'_':[0,0,0,0,0,0,31],
    2:[14,17,1,2,4,8,31],'?':[14,17,1,6,4,0,4],
    A:[14,17,17,31,17,17,17],B:[30,17,17,30,17,17,30],C:[15,16,16,16,16,16,15],
    D:[30,17,17,17,17,17,30],E:[31,16,16,30,16,16,31],F:[31,16,16,30,16,16,16],
    G:[15,16,16,23,17,17,15],H:[17,17,17,31,17,17,17],I:[31,4,4,4,4,4,31],
    J:[7,2,2,2,2,18,12],K:[17,18,20,24,20,18,17],L:[16,16,16,16,16,16,31],
    M:[17,27,21,21,17,17,17],N:[17,25,25,21,19,19,17],O:[14,17,17,17,17,17,14],
    P:[30,17,17,30,16,16,16],Q:[14,17,17,17,21,18,13],R:[30,17,17,30,20,18,17],
    S:[15,16,16,14,1,1,30],T:[31,4,4,4,4,4,4],U:[17,17,17,17,17,17,14],
    V:[17,17,17,17,17,10,4],W:[17,17,17,21,21,21,10],X:[17,17,10,4,10,17,17],
    Y:[17,17,10,4,4,4,4],Z:[31,1,2,4,8,16,31],
    1:[4,12,4,4,4,4,14],3:[30,1,1,14,1,1,30],4:[2,6,10,18,31,2,2],
    '>':[0,16,8,4,8,16,0],'+':[0,4,4,31,4,4,0],'.':[0,0,0,0,0,6,6],
    '(':[2,4,8,8,8,4,2],')':[8,4,2,2,2,4,8],':':[0,4,4,0,4,4,0],
    '!':[4,4,4,4,4,0,4],'/':[1,1,2,4,8,16,16]
};
function text(x,y,s,col,k=1){
    for(let i=0;i<s.length;i++,x+=6*k){
        const a=letters[s[i]];
        if(a) for(let j=0;j<7;j++) for(let b=0;b<5;b++)
            if(a[j]&(16>>b)) rect(x+b*k,y+j*k,k,k,col);
    }
}
const cyan=0x40f4eb, ink=0x061620, white=0xfff4d7, orange=0xff9538;
function brand(id,color){
    pill(5,4,22,13,3,color); text(11,7,id,ink); text(34,7,"ZCLAW",0xffffff);
}

// Convex layers are filled by scan line. Coordinates are local to the head.
function poly(x,y,color,p){
    let low=200,hi=-200;
    for(let i=1;i<p.length;i+=2){low=min(low,p[i]);hi=max(hi,p[i])}
    for(let row=low;row<hi;row++){
        let l=500,r=-500;
        for(let i=0,j=p.length-2;i<p.length;j=i,i+=2){
            const a=p[i+1],b=p[j+1];
            if((a>row)===(b>row)) continue;
            const u=p[i]+(row-a)*(p[j]-p[i])/(b-a);
            l=min(l,u);r=max(r,u);
        }
        if(l<=r)rect(x+l,y+row,r-l+1,1,color);
    }
}
function smile(x,y,r,col){
    for(let i=-r;i<=r;i++)dot(x+i,y+R(0.47*i*i/r),1,col);
}
function mixRGB(a,b,f){
    const g=1-f;
    return R((a>>16)*g+(b>>16)*f)<<16 | R((a>>8&255)*g+(b>>8&255)*f)<<8 |
        R((a&255)*g+(b&255)*f);
}
export {W,H,c,target,bg,cache,rect,dot,line,pill,oval,spark,text,cyan,ink,white,orange,brand,poly,smile,mixRGB};
