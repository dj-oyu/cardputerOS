// Run with Node. Compare geometry before brush texture or colour is applied.
import assert from "node:assert/strict";
import {initStage} from "./shared/draw.js";
import {createScroll} from "./shared/ink-scroll.js";

const geometry=[];
function record(...numbers){
    assert.ok(numbers.every(Number.isFinite));
    geometry.push(numbers);
}
const surface={
    clear(){},
    fillRect(x,y,w,h){record(x,y,w,h)},
    fillCircle(x,y,r){record(x,y,r)},
    drawSprite(buffer,x,y,w,h,a){
        assert.equal(buffer.byteLength,4+24*10*4);
        assert.ok(w>0&&h>0);
        record(x,y,w,h,a);
    }
};
globalThis.OffscreenCanvas=class {getContext(){return surface}};
initStage();
const ctx={width:304,height:108,drawImage(){}};
function capture(render,t){
    geometry.length=0;
    render(ctx,t);
    return geometry.slice();
}
const times=[167,302,603,845,1122,1264,1410,1566,1717];
const runs=[];
for(const seed of [76452,91248,38201]){
    const render=createScroll(seed,0);
    capture(render,0);
    const run=[];
    for(const t of times){
        const frame=capture(render,t);
        assert.ok(frame.length>0);
        assert.deepEqual(capture(render,t+.01),[]);
        assert.deepEqual(frame,capture(createScroll(seed,t),0));
        assert.notDeepEqual(frame,capture(render,t+1800));
        for(const other of runs)assert.notDeepEqual(frame,other[run.length]);
        run.push(frame);
    }
    runs.push(run);
    for(const t of [0,240,420,720,1020,1200,1380,1500,1620,1800]){
        if(t)capture(render,t-.25);
        capture(render,t);
    }
    // The drop and the next opening share a centre, independent of frame rate.
    const before=capture(render,3599.75).at(-1);
    const after=capture(render,3600)[0];
    assert.deepEqual(before,after);
}
console.log("A2 nine scenes, three seeds, cache, seek and lap handoff passed");
