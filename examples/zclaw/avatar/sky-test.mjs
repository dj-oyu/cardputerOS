// Run the guest's procedural sky against a two-pixel grid and a fixed seed.
import assert from "node:assert/strict";
import {readFileSync} from "node:fs";
import {mixRGB,target} from "./shared/draw.js";
import {configureSky,fallbackClock,skyStatus} from "./shared/city.js";
const src=["clouds","city"].map(name=>readFileSync(new URL("./shared/"+name+".js",import.meta.url),"utf8")).join("\n");
function section(start,end){
    const a=src.indexOf(start), b=src.indexOf(end,a);
    assert.ok(a>=0&&b>a);
    return src.slice(a,b);
}
const pixels=new Uint32Array(304*170);
const colors=new Set();
const sheet={fillRect(x,y,w,h,color){
    assert.ok(Number.isInteger(color));
    assert.ok(x>=0&&x+w<=304&&y>=54&&y+h<=170);
    assert.ok(y+h<=96||x>=132);
    if(color)colors.add(color);
    for(let r=y;r<y+h;r++)pixels.fill(color,r*304+x,r*304+x+w);
}};
new Function("assert","pixels","sheet","mixRGB",`
const {min,max,abs,sqrt,sin,PI,round:R}=Math;
const weather={speed:2,coverage:80,thickness:88},night=false,morning=false,evening=false,lowSun=false;let sunX=136,sunY=26;
let cloudDirty,seeds=0,flashes=0;
const crypto={getRandomValues(a){a[0]=1234+(seeds++)}};
const glints=new Int16Array(40);
for(let i=0;i<20;i++)glints[2*i]=6+15*i;
function spark(){flashes++}
function rect(){}
${section("const forecast=","export function advanceClouds").replace("export function refreshTape","function refreshTape")}
${section("const sunlight=","function dawnBloom(")}
const tick=refreshTape;
tick(0);
buildClouds(154);
function checkAtlas(){
    for(let i=0;i<7;i++){
        let n=0;
        for(let x=0;x<widths[i];x++)for(let y=0;y<heights[i];y++){
            const mass=thicknessAt(i,left[i]+x,topY[i]+y);
            const idx=pixels[(sy[i]+y)*304+sx[i]+x]>>3;
            assert.equal(mass,idx>15?idx-15:Math.ceil(idx/5));
            n+=Number(mass>0);
        }
        assert.ok(n>0);
    }
}
checkAtlas();
for(let a=0;a<=255;a++){
    updateTable(a);
    for(let n=0;n<15;n++){
        const color=palette[1+n%5],v=groupAlpha[5+Math.floor(n/5)];
        for(let k=0;k<128;k++){
            const fg=k<32?color>>19:k<96?(color>>10)&63:(color>>3)&31;
            const bg=k<32?k:k<96?k-32:k-96;
            assert.equal(table[(17+n)*128+k],(fg*(v+1)+bg*(256-v))>>8);
        }
    }
}
assert.ok(Math.max(...topY)-Math.min(...topY)>50);
assert.ok(Math.max(wind[0],wind[1])<Math.min(wind[2],wind[3]));
assert.ok(Math.max(wind[2],wind[3])<Math.min(...wind.slice(4)));
const start=px.slice();
weather.speed=0;
drift(154,.25);
assert.deepEqual(px,start);
weather.speed=2;
for(let i=0;i<40;i++)drift(154,.25);
assert.ok(px[0]-start[0]<8&&px[4]-start[4]>=20);
const forms=new Set();
let uneven=false;
for(let i=0;i<16000;i++){
    drift(154,.25);
    if(i%100===0)checkAtlas();
    forms.add(previousForm);
    relight(255);castLight(154,255);
    if(Math.max(...sunlight)-Math.min(...sunlight)>.3)uneven=true;
}
assert.equal(forms.size,5);
assert.ok(uneven);
tick(899999);
assert.equal(seeds,1);
const before=pixels.slice();
tick(900000);
assert.equal(seeds,2);
assert.deepEqual(pixels,before);
left.fill(-200);
left[0]=left[1]=100;
topY.fill(12);
masks.fill(0x1fffff);
lightDirty=true;
relight(255);
assert.equal(tileLight(0,136,26),3);
assert.equal(tileLight(1,136,26),1);
assert.equal(tileLight(1,190,26),0);
assert.ok(covered(136,26,255)>.99);
left[1]=-200;
lightDirty=true;
relight(255);
const thick=covered(136,26,255);
masks.fill(0,588);
assert.ok(covered(136,26,255)<thick);
masks.fill(0x1fffff);
sunX=188;
lightDirty=true;
relight(255);
assert.equal(tileLight(0,136,26),1);
sunX=136;
lightDirty=true;
relight(255);castLight(154,255);
assert.ok(solar<.1);
assert.ok(sunlight.every(v=>v<.1));
for(let i=0;i<120;i++)reflections(i/30,154);
assert.equal(flashes,0);
relight(128);castLight(154,128);
assert.ok(solar>.49&&solar<.55);
relight(0);castLight(154,0);
assert.ok(sunlight.every(v=>v===1));
masks.fill(0);
relight(255);castLight(154,255);
assert.ok(sunlight.every(v=>v===1));
for(let i=0;i<120;i++)reflections(i/30,154);
assert.ok(flashes>0);
weather.coverage=0;
const frozen=px.slice();
drift(154,.25);
assert.deepEqual(px,frozen);
`)(assert,pixels,sheet,mixRGB);
assert.ok(colors.size>=15);
console.log("Sky mask, cloud forms, reseed, shadows and reflections OK");

// Calendar rollover on the device is independent of the preview lighting.
const labels=[];
target({fillRect(){},fillCircle(){},drawLabel(s){labels.push(s)}});
const originalNow=Date.now;
try{
    for(const [local,period,date,time] of [
        ["2026-12-31T23:59:59","auto","12/31","23:59"],
        ["2027-01-01T00:00:00","auto","01/01","00:00"],
        ["2027-01-01T00:01:00","day","01/01","00:01"],
        ["2027-01-01T06:05:00","auto","01/01","06:05"]
    ]){
        Date.now=()=>new Date(local).getTime();
        configureSky({daylight:period});
        labels.length=0;
        fallbackClock();
        assert.deepEqual(labels,[date,time]);
        assert.equal(skyStatus().light,period==="day"?"day":time==="06:05"?"morning":"night");
    }
}finally{Date.now=originalNow}
console.log("Local clock, midnight rollover and preview lighting OK");
