// Bake the four skies. rig.mjs exports the puppet separately.
import {Surface} from "./canvas.js";
import {initStage} from "../avatar/shared/draw.js";
import {beginPose} from "../avatar/shared/motion.js";
import {skyline,configureSky} from "../avatar/shared/city.js";
globalThis.OffscreenCanvas=Surface;
initStage();
const sky=new Surface(304,154),pane=new Surface(188,130);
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
let data="";
for(let i=0;i<bytes.length;i+=8192)data+=String.fromCharCode(...bytes.slice(i,i+8192));
document.body.textContent=btoa(data);
