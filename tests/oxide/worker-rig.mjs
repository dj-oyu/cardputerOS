// node tests/oxide/worker-rig.mjs run1.log run2.log ... > worker-rig.csv
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const logs=process.argv.slice(2);
assert(logs.length,'Supply QEMU logs');
console.log('run,skin,serial_us,serial_p95,signal_us,signal_p95,js_us,js_p95,age_us,age_p95,wakes,top_init_us,bottom_init_us,top_peak_B,bottom_peak_B,top_busy_pct,bottom_busy_pct,displayed,repeats,skipped,fps,unique_fps');
for(const [run,path] of logs.entries()){
    const log=readFileSync(path,'utf8');
    assert.match(log,/\[czrun\] exit 0/);
    const groups=log.split('shared: meshes=').slice(1);
    assert.equal(groups.length,2,path);
    const scenes=new Set();
    for(const group of groups){
        const base=group.match(/^(\d+) serial=(\d+)\/(\d+) async=(\d+)\/(\d+)/);
        const paint=group.match(/jsrig: paint=(\d+)\/(\d+) age=(\d+)\/(\d+)/);
        const frames=group.match(/jsrig: frames=(\d+) repeats=(\d+) skipped=(\d+) elapsed=(\d+)/);
        const workers=[...group.matchAll(/worker: id=(\d+) core=(\d+) rc=(\d+) peak=(\d+) init=(\d+) busy=(\d+) idle=(\d+) wakes=(\d+)/g)];
        assert(base && paint && frames,path);
        assert.match(group,/jsapp: VM exit 130/);
        assert.equal(workers.length,2);
        assert.notEqual(workers[0][2],workers[1][2]);
        const skin=({'7':'avatar_jelly','1':'avatar_bon'})[base[1]];
        assert(skin);
        scenes.add(skin);
        const [,count,repeat,skip,elapsed]=frames.map(Number);
        const busy=workers.map(([,id,core,rc,peak,init,run,idle,wakes],i)=>{
            assert.equal(+id,i+1);
            assert(+core>0 && +peak>0 && +init>0);
            assert([0,130].includes(+rc));
            assert.equal(+wakes,0);
            return (100*run/(+run + +idle)).toFixed(2);
        });
        assert(count>=36 && elapsed>0);
        const fps=n=>(1e6*(n-1)/elapsed).toFixed(2);
        console.log([run+1,skin,...base.slice(2),...paint.slice(1),0,
            ...workers.map(w=>w[5]),...workers.map(w=>w[4]),...busy,
            count,repeat,skip,fps(count),fps(count-repeat)].join(','));
    }
    assert.equal(scenes.size,2);
}
