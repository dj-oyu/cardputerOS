// Bake small RGB565 layers from the same rig as the HTML sketch.
// The native launcher only needs the current sky and pose, even with no VM.
import {Surface} from "./canvas.js";
import {initStage} from "../avatar/shared/draw.js";
import {bindRig,beginPose} from "../avatar/shared/motion.js";
import {skyline,configureSky} from "../avatar/shared/city.js";
import mini,{chibis} from "../avatar/characters/Chibi.js";
globalThis.OffscreenCanvas=Surface;
initStage();
bindRig(mini,"");
const sky=new Surface(304,154),pane=new Surface(188,130),tiny=new Surface(88,78);
const bytes=[];
function pack(s){
    const p=s.ctx.getImageData(0,0,s.width,s.height).data;
    for(let i=0;i<p.length;i+=4){
        const c=p[i+3]<120?0xf81f:(p[i]>>3)<<11|(p[i+1]>>2)<<5|(p[i+2]>>3);
        bytes.push(c&255,c>>8);
    }
}
pane.ctx.translate(188,0);
pane.ctx.scale(-1,1);
for(const daylight of ["morning","day","evening","night"]){
    configureSky({daylight,visible:false});
    beginPose(sky,0);
    skyline(sky,0);
    pane.ctx.drawImage(sky.canvas,123,0,181,154,0,0,188,130);
    pack(pane);
}
for(const pose of [2,3,0,4]){
    for(const t of [.38,1.05]){
        tiny.clear(0);
        beginPose(tiny,t);
        tiny.ctx.save();
        tiny.ctx.translate(-39,0);
        tiny.ctx.scale(1.9,1.9);
        chibis[pose](152,73,t);
        tiny.ctx.restore();
        pack(tiny);
    }
}
let data="";
for(let i=0;i<bytes.length;i+=8192)data+=String.fromCharCode(...bytes.slice(i,i+8192));
document.body.textContent=btoa(data);
