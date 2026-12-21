// Leave groups, counters, timers and stream adapters on SD until used.
// The global facade and its bound functions retain identity after loading.
import {active} from "./diagnostics-state.js";
let Implementation,full;
const out=process.stdout,err=process.stderr,write=out.write;
export function Console(...args) {
    if (!Implementation) {
        Implementation=import.meta.implementation();
        Object.setPrototypeOf(Console.prototype,Implementation.prototype);
    }
    return Reflect.construct(Implementation,args,new.target ?? Console);
}
const instance=Object.create(Console.prototype);
Object.defineProperty(instance,Symbol.toStringTag,{value:"console"});
function plain(args) {
    if (args.length>1 && typeof args[0]==="string" && args[0].includes("%")) return false;
    for (let i=0;i<args.length;i++) {
        const x=args[i];
        if (typeof x!=="string" && typeof x!=="boolean" &&
            !(typeof x==="number" && !Object.is(x,-0))) return false;
    }
    return true;
}
for (const name of ["log","info","debug","warn","error","dir","dirxml","time","timeEnd","timeLog",
                    "trace","assert","clear","count","countReset","group","groupEnd","groupCollapsed","table"]) {
    const simple=["log","info","debug","warn","error"].includes(name);
    const stream=name==="warn" || name==="error" ? err : out;
    instance[name]=function(...args) {
        if (simple && !full && stream.write===write && !active?.has("console."+name) && plain(args))
            return import.meta.print(...args);
        full ??= new Console(out,err);
        return full[name](...args);
    };
}
instance.Console=Console;
export const {log,info,debug,warn,error,dir,dirxml,time,timeEnd,timeLog,trace,assert,clear,
  count,countReset,group,groupEnd,groupCollapsed,table:renderTable}=instance;
export {renderTable as table};
export default instance;
