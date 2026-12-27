// node tests/oxide/rig_auto.mjs run1.log run2.log ... > rig-auto.csv
import {readFileSync} from 'node:fs';
import assert from 'node:assert/strict';

const logs=process.argv.slice(2);
assert(logs.length,'Supply QEMU logs');
console.log('run,skin,serial_us,serial_p95,signal_us,signal_p95,auto_us,auto_p95,blend_us,age_us,age_p95,signal_wakes,auto_wakes,top_frames,bottom_frames,top_busy_pct,bottom_busy_pct,displayed,repeats,fallback,skipped,mismatch,fps');
for (const [run,path] of logs.entries()) {
    const groups=readFileSync(path,'utf8').split('shared: meshes=').slice(1);
    assert.equal(groups.length,2,path);
    const scenes=new Set();
    for (const group of groups) {
        const base=group.match(/^(\d+) serial=(\d+)\/(\d+) async=(\d+)\/(\d+)/);
        const auto=group.match(/auto: bones=(\d+) paint=(\d+)\/(\d+) blend=(\d+) age=(\d+)\/(\d+)/);
        const end=group.match(/auto: frames=(\d+) repeats=(\d+) fallback=(\d+) skips=(\d+) mismatch=(\d+) elapsed=(\d+)/);
        const signals=[...group.matchAll(/shared: core=\d+ wakes=(\d+)/g)];
        const workers=[...group.matchAll(/auto: core=(\d+) frames=(\d+) busy=(\d+) idle=(\d+) skips=(\d+) missed=(\d+) errors=(\d+) irq=(\d+) wakes=(\d+)/g)];
        assert(base && auto && end,path);
        assert.equal(signals.length,2,path);
        assert.equal(workers.length,2,path);
        assert.notEqual(workers[0][1],workers[1][1]);
        const skin=+base[1]===7?'avatar_jelly':'avatar_bon';
        assert.equal(+auto[1],skin==='avatar_jelly'?19:4);
        scenes.add(skin);
        const sum=values=>values.reduce((a,b)=>a+Number(b),0);
        const wakes=sum(workers.map(w=>w[9]));
        assert.equal(wakes,0,path);
        assert.equal(+end[5],0,path);
        assert(+end[1]>=36,path);
        for (const w of workers) {
            assert.equal(+w[7],0,path);
            assert(+w[2]>=36 && +w[4]>0,path);
        }
        const busy=workers.map(w=>(100*w[3]/(+w[3]+ +w[4])).toFixed(2));
        const fps=((end[1]-1)*1e6/end[6]).toFixed(2);
        console.log([run+1,skin,...base.slice(2),...auto.slice(2),sum(signals.map(s=>s[1])),wakes,
            ...workers.map(w=>w[2]),...busy,...end.slice(1,6),fps].join(','));
    }
    assert.equal(scenes.size,2,path);
}
