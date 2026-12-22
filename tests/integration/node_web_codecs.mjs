import web,{TextEncoderStream as Encoder,TextDecoderStream as Decoder,
    CompressionStream as Zip,DecompressionStream as Unzip} from "node:stream/web";
import zlib from "node:zlib";
const check=(v,why)=>{if(!v)throw Error("codec "+why);};
check(Encoder===TextEncoderStream && Decoder===TextDecoderStream &&
    Zip===CompressionStream && Unzip===DecompressionStream && web.CompressionStream===Zip,"exports");
function chunks(...items){
    return new ReadableStream({start(c){for(const part of items)c.enqueue(part);c.close();}});
}
async function text(stream){
    let s="";
    for await(const part of stream)s+=part;
    return s;
}
const enc=new Encoder();
const dec=new Decoder("utf-8",{fatal:true,ignoreBOM:true});
check(enc.encoding==="utf-8" && dec.fatal && dec.ignoreBOM && dec.encoding==="utf-8","properties");
check(await text(chunks("日\ud83d","","\ude03本","\ud800").pipeThrough(enc).pipeThrough(dec))==="日😃本�","surrogate");
const bytes=Buffer.from("\ufeff漢字😃");
const parts=Array.from(bytes,v=>Uint8Array.of(v));
check(await text(chunks(...parts).pipeThrough(new Decoder()))==="漢字😃","split");
check(await text(chunks(...parts).pipeThrough(new Decoder("utf8",{ignoreBOM:true})))==="\ufeff漢字😃","bom");
const tail=Uint8Array.of(0xe3,0x81);
check(await text(chunks(tail).pipeThrough(new Decoder()))==="�","flush");
check(await text(chunks(tail).pipeThrough(new Decoder("utf8",{fatal:true}))).catch(e=>e) instanceof TypeError,"fatal");
console.log("web-text-ok");
const plain="abcあ😃".repeat(2048);
for(const [format,compress,decompress] of [
    ["gzip",zlib.gzipSync,zlib.gunzipSync],
    ["deflate",zlib.deflateSync,zlib.inflateSync],
    ["deflate-raw",zlib.deflateRawSync,zlib.inflateRawSync]
]){
    const input=compress(plain);
    const out=chunks(input.subarray(0,1),input.subarray(1)).pipeThrough(new Unzip(format));
    check(await text(out.pipeThrough(new Decoder()))===plain,"inflate "+format);
    const stream=chunks(plain.slice(0,111),plain.slice(111)).pipeThrough(new Encoder()).pipeThrough(new Zip(format));
    check(decompress(await new Response(stream).bytes()).toString()===plain,"deflate "+format);
    console.log("roundtrip",format);
}
let invalid;
try{new Zip("bad");}catch(e){invalid=e;}
check(invalid instanceof TypeError,"unsupported");
const bad=chunks(zlib.gzipSync("cut").subarray(0,-2)).pipeThrough(new Unzip("gzip"));
check(await new Response(bad).bytes().catch(e=>e) instanceof Error,"truncated");
if(process.platform==="cardputeros"){
    const data=Buffer.alloc(32769,65);
    data[16384]=66;
    data[32768]=67;
    const blocks=[];
    for await(const part of chunks(zlib.gzipSync(data)).pipeThrough(new Unzip("gzip"))){
        check(part.byteLength===part.buffer.byteLength && !Buffer.isBuffer(part),"owned block");
        blocks.push(part);
    }
    check(blocks.length>=3 && Buffer.concat(blocks).equals(data),"retained blocks");
}
console.log("web-codecs-ok");
