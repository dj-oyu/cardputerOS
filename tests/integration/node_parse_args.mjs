import util, {parseArgs} from "node:util";
import {parseArgs as alias} from "util";
function check(ok,label) { if (!ok) throw Error("parseArgs "+label); }
const options={
    verbose:{type:"boolean",short:"v"},
    tag:{type:"string",short:"t",multiple:true},
    color:{type:"boolean",default:true}
};
check(alias===parseArgs && util.parseArgs===parseArgs,"exports");
const args=["-vvtOK","--no-verbose","--tag=日","--","-x"];
const config={options,allowNegative:true,allowPositionals:true,tokens:true};
const parsed=parseArgs({...config,args});
const {values,tokens}=parsed;
check(args.length===5 && Object.getPrototypeOf(values)===null,"input");
check(values.verbose===false && values.tag.join()==="OK,日" && values.color===true,"values");
check(parsed.positionals.join()==="-x" && tokens.length===7,"positionals");
check(tokens[2].index===0 && tokens[2].inlineValue && tokens[2].rawName==="-t" &&
    tokens[3].name==="verbose" && tokens[3].rawName==="--no-verbose" &&
    tokens[5].kind==="option-terminator" && tokens[6].index===4,"tokens");
const loose=parseArgs({args:["--__proto__=x","--constructor=ok","-xz","a"],strict:false});
check(!Object.hasOwn(loose.values,"__proto__") && loose.values.constructor==="ok" &&
    loose.values.x && loose.values.z && loose.positionals[0]==="a" && !("tokens" in loose),"loose");
const defaults=parseArgs({args:[],options:{tag:{...options.tag,default:["a","b"]}}});
check(defaults.values.tag.join()==="a,b","defaults");
for (const [cfg,code] of [
    [{args:["--other"]},"ERR_PARSE_ARGS_UNKNOWN_OPTION"],
    [{args:["-t"]},"ERR_PARSE_ARGS_INVALID_OPTION_VALUE"],
    [{args:["-t","-v"]},"ERR_PARSE_ARGS_INVALID_OPTION_VALUE"],
    [{args:["--verbose=1"]},"ERR_PARSE_ARGS_INVALID_OPTION_VALUE"],
    [{args:["extra"]},"ERR_PARSE_ARGS_UNEXPECTED_POSITIONAL"],
    [{options:{key:{type:"boolean",short:"xy"}}},"ERR_INVALID_ARG_VALUE"],
    [{options:{key:{type:"string",multiple:true,default:[false]}}},"ERR_INVALID_ARG_TYPE"]
]) {
    let error;
    try { parseArgs({options,args:[],...cfg}); } catch (e) { error=e; }
    check(error instanceof TypeError && error.code===code,code);
}
const cli=parseArgs(config);
check(cli.values.verbose===true && cli.values.tag.join()==="first,second" &&
      cli.positionals.join()==="item" && cli.tokens[2].inlineValue===false,"argv");
console.log("args-ok");
