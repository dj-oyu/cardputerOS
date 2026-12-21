// Each row carries the big-endian representation for an unaligned view.
const rows = [
  ["UInt",0xfedcba987654,"fedcba987654"], ["Uint",0xdeadbeef,"deadbeef"],
  ["Int",-2,"fffffe"], ["Int8",-128,"80"], ["UInt8",255,"ff"], ["Uint8",254,"fe"],
  ["Int16",-32768,"8000"], ["UInt16",65535,"ffff"], ["Uint16",258,"0102"],
  ["Int32",-2147483648,"80000000"], ["UInt32",4294967295,"ffffffff"],
  ["Uint32",0x81020304,"81020304"], ["Float",-1.25,"bfa00000"],
  ["Double",-0,"8000000000000000"], ["Double",Infinity,"7ff0000000000000"],
  ["BigInt64",-(1n<<63n),"8000000000000000"],
  ["BigUint64",0xfedcba9876543210n,"fedcba9876543210"],
  ["BigUInt64",(1n<<64n)-1n,"ffffffffffffffff"],
];
if (Buffer.prototype.readUint32BE !== Buffer.prototype.readUInt32BE ||
    Buffer.prototype.readUInt16LE.call(Buffer.from([1,2]))!==513) throw Error("numeric alias");
for (let n=1;n<=6;n++) {
    rows.push(["Int",-(2**(8*n-1)),"80"+"00".repeat(n-1)]);
    rows.push(["UInt",2**(8*n)-1,"ff".repeat(n)]);
}
for (const [kind,value,hex] of rows) {
    const width = hex.length/2;
    const args = ["Int","UInt","Uint"].includes(kind) ? [1,width] : [1];
    for (const order of (kind.endsWith("8") ? [""] : ["BE","LE"])) {
        const key = kind+order;
        const wire = order==="LE" ? hex.match(/../g).reverse().join("") : hex;
        const base = Buffer.alloc(width+4,0x55);
        const buf = base.subarray(1,-1);
        if (buf["write"+key](value,...args)!==width+1 ||
            base.toString("hex")!=="5555"+wire+"5555" ||
            !Object.is(buf["read"+key](...args),value)) throw Error(key+" "+hex);
    }
}
const b = Buffer.alloc(8,0x55);
for (const [name,args,code] of [
    ["readInt8",["1"],"ERR_INVALID_ARG_TYPE"],
    ["writeUInt16LE",[65536],"ERR_OUT_OF_RANGE"],
    ["writeBigInt64BE",[1n<<63n],"ERR_OUT_OF_RANGE"],
    ["writeIntBE",[1,0,7],"ERR_OUT_OF_RANGE"],
    ["readUIntLE",[0,0],"ERR_OUT_OF_RANGE"],
    ["writeFloatBE",[1,5],"ERR_OUT_OF_RANGE"],
    ["readDoubleLE",[-1],"ERR_OUT_OF_RANGE"],
    ["readUInt32BE",[1.5],"ERR_OUT_OF_RANGE"],
]) {
    let error;
    try { b[name](...args); } catch(e) { error=e; }
    if (error?.code!==code || b.toString("hex")!=="55".repeat(8)) throw Error(name+" "+error);
}
let short;
try { b.subarray(0,3).readFloatLE(); } catch(e) { short=e; }
if (short?.code!=="ERR_BUFFER_OUT_OF_BOUNDS") throw Error("short view");
const view = Buffer.from("!!abcabc!!").subarray(2,-2);
for (const [args,first,last] of [
    [["bc"],1,4], [[Buffer.from("bc"),-3],4,1], [[new Uint8Array([98]),-1],-1,4],
    [[0x161],0,3], [["6263","hex"],1,4], [["YmM=","base64"],1,4],
    [["",99],6,6], [[Buffer.alloc(0),-99],0,0], [["a",-99],0,-1],
    [["bc",undefined,5],1,1], [["a",3,3],-1,0], [["a",NaN],0,3],
]) {
    if (view.indexOf(...args)!==first || view.lastIndexOf(...args)!==last ||
        view.includes(...args)!==(first!==-1)) throw Error("search "+args);
}
const wide = Buffer.from("abcabc","utf16le");
if (wide.indexOf("bc",3,"ucs2")!==8 || wide.lastIndexOf("bc",3,"ucs2")!==2 ||
    wide.indexOf(wide.subarray(2,6),3,"utf16le")!==2 ||
    Buffer.from([0,97,0,98,0]).includes("a","ucs2")) throw Error("wide");
const japanese = Buffer.from("あいうい");
if (japanese.indexOf("い")!==3 || japanese.lastIndexOf("い")!==9) throw Error("utf8");
const large = Buffer.alloc(512*1024,97);
const pattern = Buffer.alloc(8192,97);
pattern[8191]=98;
for (const pos of [65535,large.length-65537]) large.set(pattern,pos);
if (large.indexOf(pattern)!==65535 || large.lastIndexOf(pattern)!==large.length-65537 ||
    large.includes("z") || large.lastIndexOf(0)!==-1) throw Error("window");
// Bounded writes must leave both guard bytes and the unused suffix intact.
{
    const enc = new TextEncoder();
    // Pass a fresh concatenation to each native call. The first read may
    // linearize the engine's rope, hiding bugs in subsequent readers.
    function rope() {
        let s="";
        for (let i=0;i<40;i++) s+="abcdefghijk日";
        return s+"🙂";
    }
    const joined=Buffer.alloc(564);
    if (Buffer.byteLength(rope())!==564 || joined.write(rope())!==564 ||
        joined.toString()!==rope() || !joined.equals(Buffer.from(rope())) ||
        enc.encodeInto(rope(),joined).read!==482) throw Error("rope encoding");
    const samples = [
        ["utf8","Aé日🙂\ud800Z"],["ascii","å日🙂"],["binary","A\x00ÿ😀"],
        ["ucs-2","あ😀\ud800"],["hex","0123abx5"],["base64"," A!QID-_8="],
        ["base64url","AQID+/8"],["latin1","éÿ"],["utf16le","xyz"]
    ];
    for (const [name,text] of samples) {
        const full = Buffer.from(text,name);
        for (let limit=0;limit<=full.length+1;limit++) {
            const backing=Buffer.alloc(32,0xcc), view=backing.subarray(1,31);
            const n=view.write(text,2,limit,name);
            let expected=Math.min(full.length,limit);
            if (name==="utf8") {
                while ((full[expected]&192)===128) expected--;
                const out=new Uint8Array(limit);
                const {read,written}=enc.encodeInto(text,out);
                if (written!==expected || read!==full.subarray(0,expected).toString().length ||
                    !full.subarray(0,expected).equals(out.subarray(0,written))) throw Error("encodeInto "+limit);
            }
            if (name==="ucs-2" || name==="utf16le") expected-=expected%2;
            const reference=Buffer.alloc(32,0xcc);
            reference.set(full.subarray(0,expected),3);
            if (n!==expected || !backing.equals(reference)) throw Error("bounded "+name+" "+limit);
        }
    }
    const out=Buffer.alloc(4);
    if (out.write("12345")!==4 || out.write("ff","hex")!==1 ||
        out.write("01",1,"hex")!==1 || out.write("xy",3,4)!==1 ||
        out.toString("hex")!=="ff013378") throw Error("write overloads");
    for (const [args,code] of [
        [[1],"ERR_INVALID_ARG_TYPE"],[["x",-1],"ERR_OUT_OF_RANGE"],
        [["x",0,5],"ERR_OUT_OF_RANGE"],[["x",0.5],"ERR_OUT_OF_RANGE"],
        [["x",0,0,"unknown"],"ERR_UNKNOWN_ENCODING"]
    ]) {
        let actual;
        try { out.write(...args); } catch(e) {actual=e.code;}
        if (actual!==code) throw Error("write error "+actual);
    }
    for (const size of [2,4,8]) {
        const key="swap"+size*8, data=Buffer.alloc(65546,0xee);
        const v=data.subarray(1,-1);
        for (let i=0;i<v.length;i++) v[i]=i;
        if (v[key]()!==v || data[0]!==238 || data[data.length-1]!==238) throw Error("swap guards");
        for (let i=0;i<v.length;i++) if (v[i]!==((i^(size-1))&255)) throw Error(key);
        let code;
        try { v.subarray(1)[key](); } catch(e) { code=e.code; }
        if (code!=="ERR_INVALID_BUFFER_SIZE") throw Error("swap size");
    }
    const huge="日".repeat(200000);
    if (Buffer.byteLength(huge)!==600000 || Buffer.byteLength("ä😀\ud800")!==9 ||
        Buffer.byteLength("日","unknown")!==3 || Buffer.byteLength("01xx0","hex")!==2 ||
        Buffer.byteLength("A QI D==","base64")!==4 || Buffer.byteLength("😀","utf16le")!==4)
        throw Error("byteLength");
    const boundary="z".repeat(32767)+"😀\ud800";
    if (Buffer.byteLength(boundary)!==32774 ||
        enc.encode(boundary).subarray(-7).toString()!=="240,159,152,128,239,191,189")
        throw Error("surrogate boundary");
    if (out.write(huge)!==3 || enc.encodeInto(huge,out).read!==1) throw Error("bounded input");
}
{
    const b=Buffer.from("abcdefgh");
    if (b.copy(b,1,0,7)!==7 || b.toString()!=="aabcdefg" ||
        b.copy(b,0,1,99)!==7 || b.toString()!=="abcdefgg") throw Error("copy overlap");
    if (b.copy(b,99)!==0 || b.copy(b,"1",2.9,4)!==2 || b.toString()!=="acddefgg")
        throw Error("copy coercion");
    const target=new Uint8Array([0,99,100,100,1]);
    if (b.compare(target,1,4,1,4)!==0 || b.compare(target,1,4,1,3)!==-1 ||
        b.compare(target,1,3,1,4)!==1 || b.compare(target,9,4,9)!==0 ||
        b.compare(target,0,0)!==1) throw Error("compare ranges");
    for (const [op,code] of [
        [()=>b.copy(b,0,9),"ERR_OUT_OF_RANGE"],[()=>b.copy({},0),"ERR_INVALID_ARG_TYPE"],
        [()=>b.compare(target,0,6),"ERR_OUT_OF_RANGE"],
        [()=>b.fill(1,-1),"ERR_OUT_OF_RANGE"],[()=>b.fill("x",0,9),"ERR_OUT_OF_RANGE"],
        [()=>b.fill(Buffer.alloc(0)),"ERR_INVALID_ARG_VALUE"],
        [()=>b.fill("xx","hex"),"ERR_INVALID_ARG_VALUE"]
    ]) {
        let actual;
        try { op(); } catch(e) {actual=e.code;}
        if (actual!==code) throw Error("range error "+actual+" expected "+code);
    }
    for (const [text,encoding,hex] of [
        ["日","utf8","e697a5e697"], ["😀","utf8","f09f9880f0"],
        ["é","ucs2","e900e900e9"], ["aBcDzz","hex","abcdabcdab"],
        ["AQID","base64","0102030102"], ["","utf8","0000000000"]
    ]) {
        b.fill(255).fill(text,1,6,encoding);
        if (b.toString("hex")!=="ff"+hex+"ffff") throw Error("fill "+encoding);
    }
    // Reuse the search fixture to stay within the same 2 MiB VM.
    large.fill("abcde");
    for (let i=0;i<large.length;i++) if (large[i]!==97+i%5) throw Error("short period "+i);
    for (const [from,to] of [[0,3],[3,0]]) {
        large.fill("abcde");
        const width=70001;
        const alias=large.subarray(from,from+width);
        if (large.fill(alias,to)!==large) throw Error("fill return");
        for (let i=to;i<large.length;i++)
            if (large[i]!==97+((i-to)%width+from)%5) throw Error("aliased period "+i);
    }
}
console.log("buffer-numbers-ok");
