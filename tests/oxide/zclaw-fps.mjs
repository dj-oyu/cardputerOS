// Supply QEMU logs of the seven skins opened in settings order.
import {readFileSync} from "node:fs";
import assert from "node:assert/strict";
const skins=["avatar_sora","avatar_fox","avatar_jelly","avatar_rabbit","avatar_denjiro","avatar_bon","avatar_cat"];
if(process.argv[2]==="--steps"){
    const cap=Number(process.argv[3]);
    assert([15,30].includes(cap));
    const steps=["wait boot complete","sleep 1","serial cfg set zclaw.fps "+cap+"\\n","sleep 0.4"];
    for(const i of skins.keys()){
        // czrun searches the entire log, so anchor each wait to its own scene.
        steps.push("serial cfg set zclaw.skin "+i+"\\n","sleep 0.4","key TAB",
            "wait (?s)cfg set zclaw.skin "+i+".*?canvas: hz="+cap+" frames=120",
            "sleep 0.2","key ESC","sleep 0.85");
    }
    console.log(steps.join("; "));
    process.exit(0);
}
assert(process.argv.length>2,"Supply QEMU logs");
console.log("skin,cap,fps,mean_paint_us,paint_pct,alloc_calls,alloc_bytes,realloc_calls,gc");
for(const file of process.argv.slice(2)){
    const log=readFileSync(file,"utf8");
    assert.match(log,/\[czrun\] exit 0/);
    const scenes=log.split("jsapp: mount_us=").slice(1);
    assert.equal(scenes.length,skins.length,file);
    assert.deepEqual([...log.matchAll(/cfg set zclaw\.skin (\d+)/g)].map(m=>+m[1]),[...skins.keys()]);
    const capSetting=log.match(/cfg set zclaw\.fps (15|30)/);
    assert(capSetting);
    for(const [i,scene] of scenes.entries()){
        assert.match(scene,/cache_hit=1/);
        assert.match(scene,/VM exit 130/);
        const paint=scene.match(/canvas: paint_us=(\d+) frames=120/);
        const stats=scene.match(/canvas: hz=(\d+) frames=120 us=(\d+) alloc=(\d+) bytes=(\d+) realloc=(\d+) gc=(\d+)/);
        assert(paint && stats,skins[i]);
        const [,cap,us,...memory]=stats.map(Number);
        assert.equal(cap,+capSetting[1]);
        console.log([skins[i],cap,(120e6/us).toFixed(2),Math.round(paint[1]/120),
            (100*paint[1]/us).toFixed(2),...memory].join(","));
    }
}
