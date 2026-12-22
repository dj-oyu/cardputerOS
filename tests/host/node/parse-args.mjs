// Run with Node.js v26.15.1. Script and -e defaults need the VM and are
// exercised separately in tests/integration/node.py.
import parse from "../../../lib/node/sd/parse-args.js";
import {parseArgs as reference} from "node:util";
import {deepStrictEqual} from "node:assert";

const options={
    quiet:{type:"boolean",short:"q",default:true},
    file:{type:"string",short:"f",multiple:true}
};
const args=["-","--","--no-quiet","--quiet=false","-qqf","-q","-fx","-f",
    "--file=","--file","x","-z","--bad=a","--__proto__","--toString",""];
function run(fn,config) {
    try { return fn(config); }
    catch(e) { return [e.name,e.code,e.message]; }
}
let count=0;
for (const a of args) for (const b of args) for (let i=0;i<16;i++) {
    const config={options,args:[a,b],allowNegative:!!(i&1),tokens:!!(i&2),
        strict:!!(i&4),allowPositionals:!!(i&8)};
    deepStrictEqual(run(parse,config),run(reference,config),JSON.stringify(config));
    count++;
}
console.log(count+" parseArgs comparisons passed");
