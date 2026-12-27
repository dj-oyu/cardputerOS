// One byte per cell. The top-down sweep only reads the old row below
// and the current cell, so heat transport needs no second grid.
export const cells=32*40;
export function field(noise,temp){
    const {abs,max,min,sin}=Math;
    const lut=new Uint32Array(256),bed=new Uint8Array(cells);
    for(let h=0;h<256;h++)
        lut[h]=h<55?0:h<80?0xff321020:h<122?0xfffa4b06:
            h<170?0xffffa806:h<217?0xffffef39:0xfffffa8c;
    // A stable hot core controls the face, not a separate sprite.
    // The union is taken before quantisation: only one outside contour.
    for(let y=16;y<40;y++)for(let x=0;x<32;x++){
        const r=Math.sqrt((x-15.5)**2+(y<29?2.8:1.38)*(y-29)**2);
        bed[y*32+x]=min(180,max(0,Math.round(200-r*r*1.06)));
    }
    function step(n,fuel){
        for(let x=1;x<31;x++){
            const d=abs(x-15.5);
            const f=237+fuel-5*d-12*max(0,d-5)**2+56*sin(n*.35+x*.97)+noise[(n+x*7)&255];
            temp[1248+x]=min(255,max(0,f));
        }
        for(let y=0;y<39;y++){
            const row=y*32,phase=n*3+y*2;
            const gust=noise[(phase>>2)&255]>>2;
            const spread=y>30?4:y>22?0:-2;
            const cooling=y>26?2:y>11?5-(fuel>>4):18;
            for(let x=1;x<31;x++){
                const p=row+x,b=p+32,h=temp[b];
                const swirl=noise[((phase>>1)+(x>>2)*37)&255];
                const v=gust+(swirl>>2)+(x<16?-spread:spread);
                const side=v<0?temp[b+1]:temp[b-1];
                const mixed=h+(((side-h)*(v<0?-v:v))>>4);
                const d=x<16?15-x:x-16;
                const edge=y<25?(d>8?10:d===3||d===4?6:0):0;
                const cooled=mixed-cooling-edge-(noise[(n*5+p)&255]>>2);
                const next=cooled+((temp[p]-cooled)>>3);
                temp[p]=next>0?next:0;
            }
        }
    }
    function shade(pixels){
        for(let p=0;p<864;p++){
            const h=temp[p],floor=bed[p];
            pixels[p]=lut[h>floor?h:floor];
        }
        for(let p=864;p<1280;p++){
            const h=temp[p],floor=bed[p];
            pixels[p]=lut[floor>106 && h>floor?h:floor];
        }
    }
    return {step,shade};
}
