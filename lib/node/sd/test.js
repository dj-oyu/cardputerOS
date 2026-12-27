// Small node:test subset. Register first, then run serially in a fresh VM.
const cases=[];
let suite={name:"",before:[],after:[]};
export function test(name,fn){
    if(typeof name!=="string"||typeof fn!=="function")throw TypeError("test(name, fn)");
    cases.push({name:suite.name+name,fn,suite});
}
export default test;
export const it=test;
export function describe(name,fn){
    const parent=suite;
    suite={name:parent.name+name+" / ",before:[...parent.before],after:[...parent.after]};
    try{if(fn()?.then)throw Error("describe must be synchronous")}finally{suite=parent}
}
export function beforeEach(fn){suite.before.push(fn)}
export function afterEach(fn){suite.after.unshift(fn)}
// No deep inspection of arbitrary values or getters in the reporter.
function brief(v){
    if(v===null||typeof v==="boolean"||typeof v==="string"&&v.length<=64||
       typeof v==="number"&&Number.isFinite(v))return v;
    if(typeof v==="object"||typeof v==="function")return "["+typeof v+"]";
    return String(v).slice(0,64);
}
export async function run(){
    const failures=[];
    let pass=0,fail=0;
    for(const c of cases){
        try{
            try{
                for(const f of c.suite.before)await f();
                await c.fn();
            }finally{for(const f of c.suite.after)await f()}
            pass++;
        }catch(e){
            fail++;
            if(fail<=4){
                const row={name:c.name.slice(0,64)};
                let reason="exception";
                try{
                    reason=String(e).slice(0,240);
                    if(e?.code==="ERR_ASSERTION"){
                        row.actual=brief(e.actual);
                        row.expected=brief(e.expected);
                        row.operator=brief(e.operator);
                    }else row.error=reason.slice(0,96);
                }catch{}
                console.log("FAIL "+row.name+" "+reason);
                failures.push(row);
            }
        }
    }
    if(failures.length)console.log("# failures "+JSON.stringify(failures));
    console.log("# tests "+cases.length+" pass "+pass+" fail "+fail);
    if(fail)process.exitCode=1;
}
