// node tests/oxide/rig_bench.mjs run1.log [run2.log ...] > replay.csv
import {readFileSync} from 'node:fs';
import assert from 'node:assert/strict';

const runs=process.argv.slice(2);
const balance=runs[0]==='--balance';
if (balance) runs.shift();
const fields=balance?5:4;
const pattern=balance?/\bBAL ((?:\d+ ){10}\d+)/g:/\bRB ((?:\d+ ){16}\d+)/g;
assert(runs.length,'Supply QEMU serial logs');
const rows=new Map();
for (const path of runs) {
    const text=readFileSync(path,'utf8');
    assert.equal(text.match(/RB_DONE ok=1/g)?.length,2,path);
    const seen=new Set();
    for (const [,data] of text.matchAll(pattern)) {
        const row=data.split(' ').map(Number);
        const key=row.slice(0,fields).join(',');
        assert(!seen.has(key),key);
        seen.add(key);
        if (!rows.has(key)) rows.set(key,[]);
        rows.get(key).push(row.slice(fields));
    }
    assert.equal(seen.size,balance?22*7:22,path);
}
console.log(balance?'original,scale,bones,nodes,mode,median,p95,lastStart,finishGap,join,full':
    'original,scale,bones,nodes,solve,draw,direct,overlap,split2,split3solve,p95direct,p95overlap,p95split2,p95split3solve,fullOverlap,fullSplit2,fullSplit3solve');
for (const [key,samples] of rows) {
    assert.equal(samples.length,runs.length,key);
    const median=samples[0].map((_,i)=>samples.map(row=>row[i]).sort((a,b)=>a-b)[Math.floor(samples.length/2)]);
    console.log([key,...median].join(','));
}
