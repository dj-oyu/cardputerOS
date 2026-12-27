import {readFileSync} from "node:fs";
import {createAvatarRabbitRig} from "./outfit.js";

const clip=createAvatarRabbitRig(readFileSync("/sd/a11.rig"));
let start;
function frame(ctx,now){
    if(start===undefined)start=now;
    ctx.clear(clip.arm?0x5773c5:0x0825bd);
    clip.pose(ctx,((now-start)*.001)%(clip.frames/clip.fps));
    clip.draw(ctx,25,-198,.50);
    if(clip.arm){
        clip.arm(ctx,25,-198,.50,1);
        clip.arm(ctx,25,-198,.50,0);
    }
}
export default function App(){
    return UI.createElement(Canvas,{width:304,height:154,fps:30,onFrame:frame});
}
