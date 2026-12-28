// Install alongside progress.mjs on a test SD and run with node.
import {progressGuard} from "./progress.mjs";
function check(ok){if(!ok)throw Error("unexpected guard result")}
function stops(g){
    try{g.finish()}catch(e){if(String(e).includes("中断"))return true;throw e}
    return false;
}
for(let p=1;p<=8;p++){
    const g=progressGuard();
    for(let i=0;i<4*p;i++){
        g.tool("read_file",{path:"abcdefgh"[i%p]+".ts"},"unchanged");
        g.tool("set_expression",{key:"happy"},"happy");
        if(i===4*p-1)check(stops(g));
        else check(Boolean(g.finish())===(i===3*p-1));
    }
}
const failed=progressGuard();
for(let i=0;i<5;i++){
    if(i===2)failed.tool("edit_file",{},"saved App.tsx");
    failed.tool("run_tests",{},"Error: missing App.tsx");
    failed.tool("read_file",{path:"test"+i+".ts"},"data");
    if(i===4)check(stops(failed));
    else check(!failed.finish());
}
const g=progressGuard();
for(let i=0;i<100;i++){
    g.tool("lsp_diagnostics",{},"line "+i);
    check(!g.finish());
}
for(let i=0;i<3;i++){
    g.tool("lsp_hover",i===1?{symbol:"x",path:"a.ts"}:{path:"a.ts",symbol:"x"},"number");
    check(Boolean(g.finish())===(i===2));
}
g.tool("lsp_hover",{path:"a.ts",symbol:"x"},"string");
check(!g.finish());
for(let i=0;i<3;i++){
    g.tool("run_tests",{},"PASS /wt/lab/App.tsx {}");
    check(Boolean(g.finish())===(i===2));
}
for(let i=0;i<3;i++){
    g.tool("run_sketch",{path:"a.c"},"FAIL a frame takes 4"+i+".5 ms (C code 1"+i+" us)\n30 frames");
    check(Boolean(g.finish())===(i===2));
}
for(let i=0;i<6;i++){
    g.tool("edit_file",{find:"ab"[i%2],path:"a.c",replace:"ba"[i%2]},"saved a.c\nPASS\n30 frames, C "+i+" us\nThis is PASS number "+(i+3)+".");
    check(Boolean(g.finish())===(i===5));
}
g.tool("show_diff",{},"new patch");
check(!g.finish());
check(!g.finish()&&!g.finish()&&stops(g));
console.log("PASS progress: cycles 1-8, 100 changing results, recovery, test paths, stalls");
