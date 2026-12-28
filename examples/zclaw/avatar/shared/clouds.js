import {mixRGB} from "./draw.js";
const {sin,cos,round:R,abs,max,min,sqrt,PI}=Math;
let atlas,sheet,night,morning,evening,lowSun,sunX,sunY;
const weather={thickness:52,coverage:65,opacity:78,speed:2};
let cloudDirty=true,cloudTime=0;
export function setupClouds(surface,period,x,y){
    atlas=surface;
    sheet=atlas.getContext("2d");
    night=period==="night";morning=period==="morning";evening=period==="evening";
    lowSun=morning||evening;
    sunX=x;sunY=y;
    cloudDirty=true;
}
export function configureWeather(p){
    if(p.weather){
        for(const key of Object.keys(weather)){
            const v=p.weather[key];
            if(!Number.isFinite(v))continue;
            const limit=key==="speed"?30:100;
            const value=R(max(0,min(limit,v)));
            if(value!==weather[key]&&(key==="thickness"||key==="coverage"))cloudDirty=true;
            weather[key]=value;
        }
    }
}
// The upper strip holds two distant banks. The space beside the balloon
// holds two smaller clouds and three independent translucent veils.
const forecast=new Uint8Array(76*21), randomTape=new Uint8Array(1024);
const sx=[0,152,136,220,136,136,136],sy=[54,54,96,96,132,144,156];
const widths=[152,152,84,84,168,168,168],heights=[42,42,36,36,12,12,12];
const masks=new Uint32Array(2*7*84),px=new Float64Array(7),wind=new Float32Array(7);
const left=new Int16Array(7),topY=new Int16Array(7),alpha=new Float32Array(7);
let lightDirty=true;
const seedWord=new Uint32Array(1);
let tapePos=1024,state=0,reseedAt=0,previousForm=-1;
let palette=null;
function refillTape(){
    for(let i=0;i<randomTape.length;i++){
        state^=state<<13;state^=state>>>17;state^=state<<5;
        randomTape[i]=state>>>24;
    }
    tapePos=0;
}
function seedSky(now){
    crypto.getRandomValues(seedWord);
    state=seedWord[0]||0x658ac59;
    refillTape();
    reseedAt=now+15*60*1000;
}
export function refreshTape(now){
    if(now>=reseedAt)seedSky(now);
}
function randomBelow(n){
    if(!reseedAt)seedSky(performance.now());
    if(tapePos===randomTape.length)refillTape();
    return (randomTape[tapePos++]*n)>>8;
}
function puff(cx,base,rx,up,down,lean){
    for(let i=-rx+1;i<rx;i++){
        const q=i/rx, r=1-q*q,y=base+lean*q;
        const at=(cx+i)*21;
        if(at<0||at>=forecast.length)continue;
        for(let j=max(0,Math.ceil(y-up));j<=min(20,y+down);j++){
            const v=(j-y)/(j<y?up:down);
            const d=R(190*(r-v*v));
            if(d>forecast[at+j])forecast[at+j]=d;
        }
    }
}
function nextBank(far){
    let form=far?(randomBelow(3)===0?3:randomBelow(2)*4):1+randomBelow(3);
    if(form===previousForm)form=far?(form===4?0:4):(form===1?2:1);
    previousForm=form;
    const size=far?.55+weather.thickness*.007:.22+weather.thickness*.006;
    const height=(9+randomBelow(6))*size;
    const base=min(far?16:13,max(R(height)+3,7+randomBelow(far?10:7)));
    const width=R((far?26+randomBelow(9):13+randomBelow(6))*(.62+.0038*weather.coverage));
    const slope=randomBelow(7)-3;
    const peak=width*(.55+randomBelow(90)*.01);
    let length=width*2;
    if(form===1){ // Wind-sheared streaks with tapered, broken ends.
        for(let i=0;i<4;i++){
            const r=4+randomBelow(width-3);
            puff(r+randomBelow(length-r*2+1),base-i*1.6,r,1.4+size,1,3+slope*.6);
        }
    }else if(form===2){ // A loose train of cloudlets.
        length=0;
        for(let i=0;i<4;i++){
            const r=2+randomBelow(4);
            puff(length+r,base-randomBelow(6),r,2+size*randomBelow(6),1.8,slope*.4);
            length+=r+3+randomBelow(2);
        }
    }else{
        // Cumulus, stratocumulus or a compact rising tower. Vary the
        // envelope and the size of the secondary billows independently.
        const spread=form===4?.32:form===3?1.5:.75;
        const rise=form===3?height*.48:height;
        puff(width,base,width,2+rise*.23,2.6,slope*.4);
        const count=(far?13:6)+randomBelow(6);
        for(let i=0;i<count;i++){
            const cx=3+randomBelow(length-5);
            const q=(cx-peak)/(width*spread);
            const h=2+rise*(.55+randomBelow(50)*.01)/(1+q*q);
            const r=(far?5:3)+randomBelow(5)+R(h*.21);
            puff(max(r,cx),base-randomBelow(3),r,h,2.5,slope*.45);
        }
        const r=4+randomBelow(5);
        puff(max(r,R(peak)),base-rise*.55,r,rise*.55,4,slope*.35);
    }
}
// Advect two scales of coherent noise with the bank, independent of
// screen wrap. Do not sample the random tape again on a redraw.
const turbulence=new Uint8Array(256);

function noise(x,y){
    const p=(x>>2)+17*(y>>2),u=x&3,v=y&3;
    const a=turbulence[p&255]*(4-u)+turbulence[(p+1)&255]*u;
    const b=turbulence[(p+17)&255]*(4-u)+turbulence[(p+18)&255]*u;
    return ((a*(4-v)+b*v)>>4)-128;
}
// Three thickness classes x five shades, plus two mist densities.
// All banks share four lighting palettes: shadow, sky, halo and disk.
const entries=17,table=new Uint8Array(4*entries*128),tiles=[];
const groupAlpha=new Uint8Array(4*5);
let tableOpacity=-1;
for(let i=0;i<7;i++)tiles.push(new Uint8Array((widths[i]>>2)*((heights[i]+3)>>2)));
const density=[.48,.78,1,.12,.27],response=[.18,.1,.035,.27,.19];
function updateTable(opacity){
    if(tableOpacity===opacity)return;
    tableOpacity=opacity;
    const source=night?0xe1faff:evening?0xffdf92:morning?0xfff4df:0xfff5bc;
    const shade=night?0x22125c:evening?0x793966:0x44699c;
    for(let level=0;level<4;level++){
        for(let g=0;g<5;g++){
            const strength=level===0?1.09:level===1?1:1-response[g]*(level-1);
            groupAlpha[level*5+g]=min(255,R(opacity*density[g]*strength));
        }
        for(let n=0;n<entries;n++){
            const g=n<15?Math.floor(n/5):n-12;
            const a=groupAlpha[level*5+g],bg=256-a;
            const base=palette[n<15?1+n%5:n===15?3:1];
            const color=level===1?base:level===0?mixRGB(base,shade,.24):
                mixRGB(base,source,(level-1)*(g===2?.17:.41));
            const r=(color>>19)*(a+1),green=((color>>10)&63)*(a+1),b=((color>>3)&31)*(a+1);
            const p=(level*entries+n)*128;
            for(let k=0;k<32;k++){
                table[p+k]=(r+k*bg)>>8;
                table[p+96+k]=(b+k*bg)>>8;
            }
            for(let k=0;k<64;k++)table[p+32+k]=(green+k*bg)>>8;
        }
    }
}
function thicknessAt(i,x,y){
    const col=(x-left[i])>>1,row=(y-topY[i])>>1;
    if(col<0||row<0||col>=widths[i]/2||row>=heights[i]/2)return 0;
    const p=i*84+col;
    return ((masks[p]>>>row)&1)|(((masks[p+588]>>>row)&1)<<1);
}
function tileLight(i,x,y){
    return tiles[i][((y-topY[i])>>2)*(widths[i]>>2)+((x-left[i])>>2)]/entries;
}
function relight(opacity){
    if(!lightDirty&&tableOpacity===opacity)return;
    updateTable(opacity);
    const cx=sunX,cy=sunY,radius=night?14:lowSun?20:16;
    for(let i=0;i<7;i++){
        const map=tiles[i],stride=widths[i]>>2;
        map.fill(entries);
        if(left[i]+widths[i]<=0)continue;
        // Only tiles near the light or intersecting another bank need work.
        for(let y=2;y<heights[i]+2;y+=4){
            const dy=topY[i]+y-cy;
            if(abs(dy)>34)continue;
            for(let x=2;x<widths[i];x+=4){
                const dx=left[i]+x-cx,r=dx*dx+dy*dy;
                if(r<1156)map[(y>>2)*stride+(x>>2)]=entries*(r<radius*radius?3:2);
            }
        }
        for(let j=0;j<i;j++){
            const x0=max(0,(left[j]-left[i])>>2),x1=min(stride,(left[j]+widths[j]-left[i]+3)>>2);
            if(x1<=x0)continue;
            const y0=max(0,(topY[j]-topY[i])>>2),y1=min(map.length/stride,(topY[j]+heights[j]-topY[i]+3)>>2);
            for(let y=y0;y<y1;y++)for(let x=x0;x<x1;x++){
                const u=left[i]+4*x+2,v=topY[i]+4*y+2;
                const mass=thicknessAt(j,u,v);
                if(!mass)continue;
                const g=(j<4?0:3)+mass-1;
                const block=groupAlpha[5*tileLight(j,u,v)+g];
                if(block<60)continue;
                const k=y*stride+x;
                map[k]=max(0,map[k]-(block>160?2:1)*entries);
            }
        }
    }
    lightDirty=false;
    return true;
}
function bakeBank(i){
    sheet.fillRect(sx[i],sy[i],widths[i],heights[i],0);
    const n=widths[i]>>1, rows=heights[i]>>1;
    if(i<4){
        forecast.fill(0);
        nextBank(i<2);
    }
    const phase=randomBelow(256);
    for(let x=0;x<n;x++){
        let bits=0,high=0,depth=0,run=0,shade=0;
        const u=x+phase;
        for(let j=0;j<=rows;j++){
            let value=0;
            if(i>=4&&j<rows){
                // Frayed, wind-stretched filaments with a soft taper at both ends.
                const h=2.5+noise(u>>2,phase)*.012+(x-42)*.018;
                const d=noise(u>>1,3*j)+noise(u>>3,phase+j)*.75;
                if(d+105+weather.thickness*.6>abs(j-h)*78+(x-42)*(x-42)*.11)
                    value=d>48?17:16;
            }else if(i<4&&j<rows&&forecast[x*21+j]){
                const d=forecast[x*21+j]+noise(u,j)*.73+noise(u*2+j,2*j-u)*.48;
                if(d>42+(j<2?(2-j)*55:0)){
                    const light=depth+d*.22+noise(u+91,j*2)*min(1,depth*.004)*1.35;
                    value=light<55?1:light<155?2:light<310?3:light<490?4:5;
                    const mass=d*alpha[i]+min(60,depth*.14);
                    value+=mass<92?0:mass<160?5:10;
                    depth=depth*.82+d*.77;
                }
            }
            if(value){
                const group=value>15?value-15:value>10?3:value>5?2:1;
                if(group&1)bits|=1<<j;
                if(group&2)high|=1<<j;
            }
            else depth*=.32;
            if(value!==shade){
                if(shade)sheet.fillRect(sx[i]+2*x,sy[i]+2*run,2,2*(j-run),shade<<3);
                run=j;shade=value;
            }
        }
        masks[i*84+x]=bits;masks[588+i*84+x]=high;
    }
}
function placeBank(i,height,initial){
    const far=i<2,mid=i<4;
    // Stagger the heights within each depth, leaving room above the roofs.
    const range=max(10,height-32-heights[i]);
    const band=!initial?randomBelow(101)*.01:far?i:mid?3-i:(i-4)*.5;
    topY[i]=R(range*(band*.65+randomBelow(36)*.01));
    wind[i]=(far?26:mid?53:100)*.01+randomBelow(far?11:mid?18:38)*.01;
    alpha[i]=(far?.96:mid?.62:.15)+randomBelow(far?5:mid?21:14)*.01;
    if(initial){
        px[i]=(far?i*210-14:mid?(i-2)*183+53:(i-4)*147-94)+randomBelow(57)-28;
    }else{
        px[i]=-widths[i]-randomBelow(32)-max(0,65-weather.coverage)*4;
    }
    left[i]=R(px[i]);
    bakeBank(i);
}
function buildClouds(height){
    palette=night?[0,0xffb7ed,0xff7dd3,0xdf62cf,0x9d53cf,0x6542b9]:
        morning?[0,0xffffff,0xf4fcff,0xe3f5ff,0xc4e2f5,0x9abddc]:evening?[0,0xfffbca,0xffdaae,0xffb79d,0xdb8a9f,0xae7ba4]:[0,0xffffff,0xf1fbff,0xd4ecff,0xaccff6,0x87b1e5];
    for(let i=0;i<256;i++)turbulence[i]=randomBelow(256);
    tableOpacity=-1;
    lightDirty=true;
    for(let i=0;i<7;i++)placeBank(i,height,true);
    cloudDirty=false;
}
function drift(height,dt){
    if(!weather.coverage||!weather.speed)return;
    for(let i=0;i<7;i++){
        px[i]+=dt*weather.speed*wind[i];
        const x=R(px[i]);
        if(x===left[i])continue;
        lightDirty=true;
        if(x>=304)placeBank(i,height,false);
        else left[i]=x;
    }
}
function drawBanks(ctx,opacity){
    for(let i=0;i<7;i++){
        if(left[i]+widths[i]<=0)continue;
        ctx.drawIndexed(atlas,left[i],topY[i],sx[i],sy[i],widths[i],heights[i],table.buffer,tiles[i].buffer);
    }
}
function covered(x,y){
    let transmission=1;
    for(let i=0;i<7;i++){
        const mass=thicknessAt(i,x,y);
        if(mass)transmission*=1-groupAlpha[tileLight(i,x,y)*5+(i<4?0:3)+mass-1]/255;
    }
    return 1-transmission;
}
// 0: unchanged, 1: lighting or position changed, 2: new cloud shapes.
export function advanceClouds(height,t){
    const now=performance.now();
    refreshTape(now);
    const rebuilt=cloudDirty;
    if(cloudDirty){buildClouds(height);cloudTime=t}
    drift(height,max(0,min(.25,t-cloudTime)));
    cloudTime=t;
    const opacity=R(weather.opacity*2.55*min(1,weather.coverage/45));
    const changed=relight(opacity);
    return rebuilt?2:changed?1:0;
}
export {weather,randomBelow,covered,drawBanks,tableOpacity as opacity};
