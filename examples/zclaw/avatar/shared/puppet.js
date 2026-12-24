import {createRig,sprite} from "./motion.js";

// Bone indices are parent-first. Painting order is independent so a hand
// can pass behind a prop while retaining its parent arm's transform.
export function createPuppet(count,animate,paint){
    const {key,pose}=createRig(count);
    let rows,phase,originX,originY;
    function bone(id,parent,x,y,angle=0){
        key(phase,id,parent,x,y,angle);
    }
    function keys(k,t){
        phase=k;
        animate(bone,t);
    }
    function part(id,asset,w,h,ax=.5,ay=.5){
        const n=12*id+7;
        sprite(asset,originX+rows[n],originY+rows[n+1],w,h,
            Math.atan2(rows[n+3],rows[n+2]),ax,ay);
    }
    function draw(x,y,t){
        originX=x;originY=y;
        rows=pose(t,keys);
        paint(part,t);
    }
    // Export local transforms, not the composed pose. Native Home uses the
    // same parent indices, pivots and painter's order as the JS preview.
    draw.sample=t=>{
        const bones=[],layers=[];
        animate((id,parent,x,y,a=0)=>{bones[id]={parent,x,y,a}},t);
        paint((id,asset,w,h,ax=.5,ay=.5)=>layers.push({id,asset,w,h,ax,ay}),t);
        return {bones,layers};
    };
    return draw;
}
