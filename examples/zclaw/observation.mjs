// Select from device capabilities, never from the wording of a request.
// A check covers a specific input revision. Tool calls in one assistant
// message share a queue. A later write invalidates earlier checks.
export const checks={
    lsp_diagnostics:"TypeScript",
    node_test:"node --test",
    run_tests:"GUI",
    run_sketch:"TinyGL"
};
export function observations(){
    const pending=new Map(),latest=new Map();
    let revision=0,previousCount=null,previousState;
    const edits=new Set();
    // Only count distinct saved revisions. Changing logs or comments must
    // not reset a run of identical failed checks.
    const stalls=new Map();
    let warning="",halt="";
    // Snapshot once per model reply, even when it requested multiple tools.
    let spent=0;
    function usage(n){
        spent=spent!==null&&Number.isSafeInteger(n)&&n>0?spent+n:null;
        return spent??0;
    }
    function track(k,title,state,evidence){
        if(state==="SKIPPED"||state==="EMPTY")return;
        if(state!=="RED"&&state!=="ERROR"){stalls.delete(k);return}
        if(!evidence)return;
        const prev=stalls.get(k);
        if(prev?.revision===revision&&prev.evidence===evidence)return;
        const times=prev?.evidence===evidence?prev.times+1:1;
        const first=times===1?spent:prev.first;
        const warned=times>1&&prev.warned;
        const retry=first>0&&spent!==null?spent-first:0;
        const early=times===2&&retry>0&&retry>=first;
        stalls.set(k,{evidence,revision,times,first,warned:warned||early||times>=3});
        if(!warned&&(early||times===3))warning=title+" の同じ失敗が変更後も"+times+"回続きました。"+(retry?"初回失敗まで"+first+" tok、以後"+retry+" tok。":"")+"編集を止めて元の依頼と実測値・期待値を照合し、別の根拠で実装とテストのどちらが誤りか確認してください。実測値に合わせるだけの期待値変更は禁止。判断できなければ未解決と報告してください。";
        if(times>=5)halt=title+" の失敗が5回変化しないため編集を停止。元の依頼に照らし、失敗内容と確認が必要な点を報告してください。";
    }
    const key=(name,path)=>name==="run_sketch"?name+":"+path:name;
    function need(name,path){
        const k=key(name,path);
        latest.delete(k);
        pending.set(k,{name,path});
    }
    function changed(path,hasApp,existing){
        revision++;
        if(path.endsWith(".c")){
            need("run_sketch",path);
            return;
        }
        const test=/(?:^|\.)test\.[jt]sx?$/.test(path);
        if(test)edits.add(existing?"existing test edited":"new test");
        else edits.add("implementation edited");
        if(/\.tsx?$/.test(path))need("lsp_diagnostics");
        need("node_test");
        if(!test&&hasApp)need("run_tests");
    }
    // HEAD changed. We have no per-file index delta, so invalidate all
    // facts and recheck the available entry points in the new tree.
    function switched(files){
        revision++;
        pending.clear();
        latest.clear();
        stalls.clear();
        warning="";
        previousCount=null;
        previousState=undefined;
        edits.clear();
        edits.add("HEAD changed");
        if(files.some(p=>/\.tsx?$/.test(p)))need("lsp_diagnostics");
        if(files.some(p=>/\.[jt]sx?$/.test(p)))need("node_test");
        if(files.includes("App.tsx"))need("run_tests");
        for(const p of files)if(p.endsWith(".c"))need("run_sketch",p);
    }
    function finish(name,path,state,detail="",count,report){
        const k=key(name,path);
        pending.delete(k);
        const title=checks[name]+(name==="run_sketch"?" "+path:"");
        const flags=[];
        if(name==="node_test"){
            flags.push(...edits);
            if(previousState==="RED"&&state==="GREEN"&&edits.has("existing test edited"))
                flags.push("RED to GREEN with changed tests; review expectations");
            previousState=state;
            edits.clear();
            if(count!==undefined){
                if(previousCount!==null&&count<previousCount)
                    flags.push("test count decreased "+previousCount+" -> "+count);
                previousCount=count;
            }
        }
        const evidence=report?.signature??(name==="node_test"&&state==="RED"?"":
            detail.replace(/\b\d+(:\d+)?\s*\t/g,"").slice(0,384));
        track(k,title,state,evidence);
        const summary=title+" r"+revision+" "+state;
        latest.set(k,{summary,state});
        return "[Observation] "+summary+(flags.length?" ("+flags.join(", ")+")":"")+
            (detail?"\n"+detail:"");
    }
    return {usage,changed,switched,finish,
        due:()=>[...pending.values()],
        warning(){const s=warning;warning="";return s},
        halt:()=>halt,
        lamp(){
            let passed=false;
            for(const {state} of latest.values()){
                if(state==="RED"||state==="ERROR")return 2;
                if(state==="PASS"||state==="GREEN")passed=true;
            }
            return passed?1:0;
        },
        gaps:()=>[...latest.values()].filter(x=>!["GREEN","PASS"].includes(x.state)).map(x=>x.summary)
    };
}

// A compiler failure is not evidence that a new assertion caught the bug.
export function nodeResult(output,failed){
    const text=output.trim(),last=text.split("\n").pop();
    const match=/^# tests (\d+) pass (\d+) fail (\d+)$/.exec(last);
    const [count,pass,fail]=match?match.slice(1).map(Number):[];
    if(!Number.isSafeInteger(count)||count!==pass+fail||failed&&fail===0)
        return {state:"ERROR",detail:text.slice(-1200)||"No complete test report"};
    const red=fail>0,previous=text.split("\n").at(-2)?.trim();
    let failures=[];
    if(red&&previous?.startsWith("# failures ")){
        try{
            const rows=JSON.parse(previous.slice(11));
            if(Array.isArray(rows)&&rows.length===Math.min(4,fail)&&rows.every(x=>typeof x?.name==="string"))
                failures=rows;
        }catch{}
    }
    const report={count,pass,fail,failures};
    if(failures.length)report.signature=JSON.stringify([fail,failures]);
    else if(red){
        // Older runners emit FAIL lines without the structured trailer.
        const lines=text.split("\n").filter(s=>s.startsWith("FAIL ")).slice(-4);
        if(lines.length===Math.min(fail,4))
            report.signature=JSON.stringify([fail,lines.map(s=>s.trim().slice(0,256))]);
    }
    const stats="tests="+count+" passed="+pass+" failed="+fail;
    const detail=failures.length?stats+"\n"+JSON.stringify(failures):
        red?stats+"\n"+text.slice(-1100):stats+"\n"+last;
    return {state:red?"RED":count?"GREEN":"EMPTY",count,detail,report};
}
