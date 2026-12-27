// node tests/oxide/worker-start-report.mjs oxc.log oxb.log
// node tests/oxide/worker-start-report.mjs --compare-oxb before1.log before2.log after1.log after2.log
import {readFileSync} from "node:fs";
import assert from "node:assert/strict";
const logs=process.argv.slice(2);
const compare=logs[0]==="--compare-oxb";
if(compare)logs.shift();
assert(logs.length>=2 && logs.length%2===0);
if(!compare)assert.equal(logs.length,2);
const rows=[["cache","method","skin","pair","spawn_us","first_us","interval45_us","missed",
    "core","init_us","entry_us","image_bytes","peak_bytes","run_us","wait_us","busy_pct"]];
for(const [i,file] of logs.entries()){
    const text=readFileSync(file,"utf8");
    assert.match(text,/WORKER_START_OK/);
    assert.match(text,/live=0 fs_live=0/);
    assert.match(text,/\[czrun\] exit 0/);
    const entries=new Map([...text.matchAll(/owentry: id=(\d+) image=(\d+) us=(\d+)/g)]
        .map(([,id,size,us])=>[+id,[+size,+us]]));
    const workers=new Map([...text.matchAll(/worker: id=(\d+) core=(\d+) rc=(\d+) peak=(\d+) init=(\d+) busy=(\d+) idle=(\d+) wakes=(\d+)/g)]
        .map(m=>[+m[1],m.slice(2).map(Number)]));
    assert.equal(workers.size,16);
    assert.equal(entries.size,16);
    assert.equal([...text.matchAll(/owload: hit=1 refs=2 /g)].length,4);
    const pairs=[...text.matchAll(/START_BENCH (avatar_jelly|avatar_bon) (literal|file) (\d+) (\d+) (\d+) (\d+)/g)];
    assert.equal(pairs.length,8);
    for(const [k,[,skin,method,spawn,first,interval,missed]] of pairs.entries()){
        const id=2*k+1;
        assert.notEqual(workers.get(id)[0],workers.get(id+1)[0]);
        for(const n of [id,id+1]){
            const [image,entry]=entries.get(n);
            assert.equal(image>0,method==="file" && (compare||i===1));
            const [core,rc,peak,init,busy,idle,wakes]=workers.get(n);
            // The parent terminates both non-returning scripts.
            assert([0,1,130].includes(rc) && idle>0 && !wakes);
            rows.push([compare||i?"oxb":"oxc",method,skin,k+1,spawn,first,interval,missed,core,init,entry,image,
                peak,busy,idle,(100*busy/(busy+idle)).toFixed(2)]);
            if(compare)rows.at(-1).unshift(i<logs.length/2?"before":"after",1+i%(logs.length/2));
        }
    }
}
if(compare)rows[0].unshift("version","boot");
console.log(rows.map(r=>r.join(",")).join("\n"));
