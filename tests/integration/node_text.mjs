import buffer, {Buffer, isAscii, isUtf8, atob as decode64, btoa as encode64} from "node:buffer";
import {StringDecoder} from "node:string_decoder";
function check(ok,key) { if (!ok) throw Error("byte text "+key); }
check(buffer.isAscii===isAscii && buffer.isUtf8===isUtf8,"exports");
check(isAscii(new ArrayBuffer(0)) && isUtf8(new Uint8Array()),"empty");
const all = Buffer.alloc(258,255);
for (let i=0;i<256;i++) all[1+i]=i;
check(buffer.atob===atob && buffer.btoa===btoa && decode64===atob && encode64===btoa,"base64 exports");
const binary=all.toString("latin1",1,257);
check(btoa(binary)===all.toString("base64",1,257) && atob(btoa(binary))===binary,"binary string");
check(atob("Y \tQ\r=\n=\f")==="a" && atob("/x")==="ÿ" && atob("")==="" && btoa("")==="","html");
check(btoa(undefined)==="dW5kZWZpbmVk","explicit undefined");
for (const fn of [atob,btoa]) {
    let err;
    try { fn(); } catch(e) { err=e; }
    check(err instanceof TypeError && err.code==="ERR_MISSING_ARGS","missing");
}
for (const [fn,value,code] of [[btoa,"Ā",5],[btoa,"😀",5],[atob,"YQ=",5],[atob,"AA-_",5],
    [atob,"!!!!",5],[atob,"Q",5],[atob,"YQ===",5],[structuredClone,()=>{},25]]) {
    let err;
    try { fn(value); } catch(e) { err=e; }
    check(err instanceof DOMException && err.code===code,"DOMException "+value);
}
check(AbortSignal.abort().reason instanceof DOMException && AbortSignal.abort().reason.code===20,"abort");
const reason=AbortSignal.abort().reason;
const cloned=structuredClone([reason,reason]);
check(cloned[0]!==reason && cloned[0]===cloned[1] && cloned[0] instanceof DOMException &&
    cloned[0].code===DOMException.ABORT_ERR && cloned[0].message===reason.message,"clone exception");
for (const name of ["latin1","binary","ascii"]) {
    const s=all.toString(name,1,257);
    check(s.length===256,name);
    for (let i=0;i<256;i++) check(s.charCodeAt(i)===(i & (name==="ascii"?127:255)),name+" "+i);
}
check(!isAscii(all) && isAscii(all.subarray(1,129)) && !isUtf8(all),"view");
check(isAscii(new Uint16Array(new Uint8Array([255,255,1,2,255,255]).buffer,2,1)),"typed range");
for (const bad of ["abc",new DataView(new ArrayBuffer(2)),null]) {
    let code;
    try { isUtf8(bad); } catch (e) { code=e.code; }
    check(code==="ERR_INVALID_ARG_TYPE","input type");
}
function wide() {
    const raw=Buffer.alloc(131074);
    for (let i=0;i<65536;i++) { raw[1+2*i]=i;raw[2+2*i]=i>>8; }
    const text=raw.toString("utf16le",1);
    check(text.length===65536,"ignore final byte");
    for (let i=0;i<text.length;i++) if (text.charCodeAt(i)!==i) throw Error("unit "+i);
    check(raw.toString("ucs-2",1,513)===all.toString("binary",1,257),"compact");
    check(raw.toString("utf-16le",3,4)==="","odd");
    const decoder=new StringDecoder("ucs2");
    const bytes=Buffer.from("x🙂日","utf16le");
    check(decoder.write(bytes.subarray(0,4))+decoder.end(bytes.subarray(4))==="x🙂日","split pair");
}
wide();
const data=Buffer.alloc(100003,65);
check(isAscii(data) && isUtf8(data),"large ascii");
for (let n=1;n<=3;n++) {
    data.fill(65);
    data.set([240,159,153,130],32768-n);
    check(isUtf8(data) && !isAscii(data),"cross block "+n);
    data[32768]=0xff;
    check(!isUtf8(data),"bad cross block "+n);
}
for (const hex of ["80","c080","eda080","f4908080","f09f99","e282","ff"])
    check(!isUtf8(Buffer.from(hex,"hex")),hex);
const fatal=new TextDecoder("utf8",{fatal:true});
check(fatal.decode(Buffer.from("\ufffd"))==="\ufffd","literal replacement");
let failed=false;
try { fatal.decode(Buffer.from("eda080","hex")); } catch(e) { failed=e instanceof TypeError; }
check(failed && fatal.decode(Buffer.from("日"))==="日","fatal and reuse");
console.log("byte-text-ok");
