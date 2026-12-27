import assert from "node:assert/strict";
import {observations,nodeResult} from "../../examples/zclaw/observation.mjs";
import {progressGuard} from "../../examples/zclaw/progress.mjs";
const o=observations(), due=()=>o.due().map(x=>x.path||x.name);
assert.deepEqual(due(),[]);
o.changed("test.ts",true,false);
o.changed("lib.test.tsx",true,true);
assert.deepEqual(due(),["lsp_diagnostics","node_test"]);
assert.match(o.finish("node_test",null,"RED","",2),/new test, existing test edited/);
o.changed("lib.test.tsx",true,true);
const risk=o.finish("node_test",null,"GREEN","",1);
assert.match(risk,/review expectations/);
assert.match(risk,/test count decreased 2 -> 1/);
o.changed("App.tsx",true,true);
assert.deepEqual(due(),["lsp_diagnostics","node_test","run_tests"]);
o.finish("run_tests",null,"SMOKE");
o.finish("node_test",null,"SKIPPED");
o.finish("lsp_diagnostics",null,"PASS");
assert.deepEqual(o.gaps(),["GUI r4 SMOKE","node --test r4 SKIPPED"]);
o.changed("a.c");o.changed("b.c");o.changed("a.c");
assert.deepEqual(due(),["a.c","b.c"]);
o.switched(["x.js","b.c"]);
assert.deepEqual(due(),["node_test","b.c"]);
assert.deepEqual(o.gaps(),[]);
assert.doesNotMatch(o.finish("node_test",null,"EMPTY","",0),/decreased/);
for(const [output,failed,state] of [
    ["# tests 0 pass 0 fail 0",false,"EMPTY"],
    ["# tests 2 pass 2 fail 0",false,"GREEN"],
    ["# tests 1 pass 0 fail 1",true,"RED"],
    ["compiler failed",true,"ERROR"],
    ["# tests 1 pass 0 fail 0",false,"ERROR"],
    ["# tests 1 pass 1 fail 0",true,"ERROR"],
    ["# tests 1 pass 1 fail 0\nincomplete",false,"ERROR"]
])assert.equal(nodeResult(output,failed).state,state);
const guard=progressGuard();
for(let i=0;i<3;i++){
    guard.tool("run_tests",{},"[Observation] GUI r1 SMOKE","SMOKE");
    guard.finish();
}
const sample=actual=>nodeResult("FAIL ignores unrelated output\n# failures "+
    JSON.stringify([{name:"weekday",actual,expected:6,operator:"strictEqual"}])+
    "\n# tests 1 pass 0 fail 1",true);
const loop=observations();
function record(actual){
    const r=sample(actual);
    return loop.finish("node_test",null,r.state,r.detail,r.count,r.report);
}
assert.equal(loop.lamp(),0);
loop.changed("index.ts");
assert.match(record(5),/"actual":5,"expected":6/);
loop.finish("lsp_diagnostics",null,"PASS");
assert.equal(loop.lamp(),2);
for(let i=0;i<6;i++)record(5);
assert.equal(loop.warning(),"");
assert.equal(loop.halt(),"");
loop.changed("index.ts");
record(5);
loop.switched(["index.ts"]);
assert.equal(loop.lamp(),0);
loop.finish("node_test",null,"GREEN","",1);
assert.equal(loop.lamp(),1);
for(const v of [5,5,4,4]){
    loop.changed("index.ts");
    record(v);
    assert.equal(loop.warning(),"");
}
for(let i=3;i<=5;i++){
    loop.changed("index.ts");
    record(4);
    assert.equal(!!loop.warning(),i===3);
    assert.equal(loop.warning(),"");
    assert.equal(!!loop.halt(),i===5);
}
assert.equal(nodeResult("# failures [null]\n# tests 1 pass 0 fail 1",true).report.signature,undefined);
const legacy=debug=>nodeResult(debug+"\nFAIL value mismatch\n# tests 1 pass 0 fail 1",true).report.signature;
assert.ok(legacy("debug 1"));
assert.equal(legacy("debug 1"),legacy("debug 2"));
for(const retry of [99,100,undefined]){
    const monitor=observations();
    function fail(n,signature="same"){
        const total=monitor.usage(n);
        monitor.changed("v.js");
        monitor.finish("node_test",null,"RED","",1,{signature});
        return total;
    }
    assert.equal(fail(100),100);
    assert.equal(fail(retry),retry?100+retry:0);
    assert.equal(!!monitor.warning(),retry===100);
    monitor.usage(500);
    monitor.finish("node_test",null,"RED","",1,{signature:"same"});
    assert.equal(monitor.warning(),"");
    fail(1);
    assert.equal(!!monitor.warning(),retry!==100);
    assert.equal(monitor.halt(),"");
    fail(5000,"different");
    assert.equal(monitor.warning(),"");
}
console.log("PASS observation rules");
