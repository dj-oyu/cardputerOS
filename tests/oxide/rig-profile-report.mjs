// node tests/oxide/rig-profile-report.mjs run1.log run2.log run3.log
import {readFileSync} from "node:fs";
import assert from "node:assert/strict";
const logs=process.argv.slice(2);
assert(logs.length);
const fields=["total","clear","keys","pose","geometry","draw","publish","unlock"];
const output=[["run","skin","band","variant",...fields.flatMap(k=>[k+"_us",k+"_p95"])].join(",")];
for(const [index,file] of logs.entries()){
    const log=readFileSync(file,"utf8");
    assert.match(log,/RIG_PROFILE_OK/);
    assert.match(log,/live=0 fs_live=0/);
    assert.match(log,/\[czrun\] exit 0/);
    assert.equal([...log.matchAll(/worker: id=\d+ core=[1-3] rc=0 .* wakes=0/g)].length,48);
    const seen=new Set();
    for(const [,seq,skin,band,variant,values] of log.matchAll(/RPROF (\d+) (avatar_jelly|avatar_bon) ([01]) (\w+) ([0-9,]+)/g)){
        const key=seq+"/"+band;
        assert(!seen.has(key));
        seen.add(key);
        const row=values.split(",");
        assert.equal(row.length,variant==="stages"?16:2);
        row.length=16;
        output.push([index+1,skin,band,+seq>=23?"baseEnd":variant,...row].join(","));
    }
    assert.equal(seen.size,48);
}
console.log(output.join("\n"));
