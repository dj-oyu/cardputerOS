// Keep references to the last 32 results, never copy a file or scan prose.
// Tool schemas have flat string arguments, plus ui_types.symbols (string[]).
function same(a,b){
    if(a.name!==b.name || a.result!==b.result || a.keys.length!==b.keys.length)return false;
    return a.keys.every((k,i)=>{
        if(k!==b.keys[i])return false;
        const x=a.args[k],y=b.args[k];
        return x===y || (Array.isArray(x)&&Array.isArray(y)&&x.length===y.length&&x.every((v,j)=>v===y[j]));
    });
}

export function progressGuard(){
    const recent=[];
    let stalled=0,worked=false,warned=false;
    let failedTest="",failures=0;
    return {
        tool(name,args,answer,checkState){
            if(name==="set_expression")return;
            worked=true;
            // Interleaved reads can hide an unchanged test failure from the cycle detector.
            if(name==="run_tests"){
                if(checkState ? !["ERROR","RED"].includes(checkState) : answer.startsWith("PASS "))failures=0;
                else{
                    failures=answer===failedTest?failures+1:1;
                    failedTest=answer;
                }
            }else if((name==="edit_file"&&answer.startsWith("saved "))||
                     (name==="git"&&/^(?:git |czgit )?(switch|merge) /.test(args.command)))failures=0;
            const result=name==="run_sketch"||name==="edit_file"?answer.replace(/\d+(\.\d+)? (?=[um]s\b)|PASS number \d+/g,""):answer;     // timings and counts
            if(recent.length===32)recent.shift();
            recent.push({name,args,keys:Object.keys(args).sort(),result});
        },
        finish(){
            if(!worked){
                if(++stalled>=3)throw Error("有効な操作が3回続けて得られないため中断しました。");
                return "";
            }
            worked=false;
            stalled=0;
            if(failures>=3)throw Error("変更なしでGUI実行が3回同じ原因で失敗したため中断しました。"+failedTest.slice(0,120));
            const n=recent.length;
            for(let period=1;period<=8 && n>=3*period;period++){
                let span=period;
                while(span<n && same(recent[n-span-1],recent[n-span-1+period]))span++;
                if(span<3*period)continue;
                if(warned && span>=4*period)
                    throw Error("同じ操作と結果の繰り返しを検出して中断しました。"+recent[n-1].name);
                if(!warned){
                    warned=true;
                    return period+"手の操作と結果が3周以上同じです。既存の結果を使い、別の手段を試すか調査結果を報告してください。";
                }
                return "";
            }
            warned=false;
            return "";
        }
    };
}
