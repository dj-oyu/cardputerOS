import fs, {Dir,Dirent,opendirSync} from "node:fs";
import {opendir,readdir,mkdir,writeFile} from "node:fs/promises";
function check(value,label) { if (!value) throw Error("dir "+label); }
const base="/tmp/dir-test";
await mkdir(base+"/deep/more",{recursive:true});
await writeFile(base+"/a.txt","A");
await writeFile(base+"/deep/more/日本","B");
check((await readdir(base)).join()==="a.txt,deep","sorted");
const all=await readdir(base,{recursive:true});
check(all.sort().join()==="a.txt,deep,deep/more,deep/more/日本","recursive");
const types=await readdir(base,{recursive:true,withFileTypes:true});
check(types.every(d=>d instanceof Dirent && !d.isSymbolicLink() && !d.isSocket()) &&
    types.filter(d=>d.isDirectory()).length===2 &&
    types.some(d=>d.isFile() && d.name==="日本" && d.parentPath===base+"/deep/more"),"types");
const names=await readdir(base+"/deep/more","buffer");
check(Buffer.isBuffer(names[0]) && names[0].toString()==="日本","binary");
const entries=await new Promise((resolve,reject)=>fs.readdir(base,{withFileTypes:true,encoding:"buffer"},
    (e,v)=>e?reject(e):resolve(v)));
check(entries.some(item=>item.isFile() && Buffer.isBuffer(item.name) && item.name.toString()==="a.txt"),"callback list");
const queued=await opendir(base,{bufferSize:1});
const pending=queued.read();
function throwsCode(fn,code) {
    try { fn(); } catch (err) { if (err.code===code) return; throw err; }
    throw Error("missing "+code);
}
throwsCode(()=>queued.readSync(),"ERR_DIR_CONCURRENT_OPERATION");
throwsCode(()=>queued.closeSync(),"ERR_DIR_CONCURRENT_OPERATION");
const closing=queued.close();
check(await pending instanceof Dirent,"close after read");
await closing;
throwsCode(()=>queued.readSync(),"ERR_DIR_CLOSED");
throwsCode(()=>queued.closeSync(),"ERR_DIR_CLOSED");
{
    using walk=opendirSync(Buffer.from(base),{bufferSize:1,recursive:true});
    const paths=[];
    for (let d; (d=walk.readSync()); ) paths.push(d.parentPath+"/"+d.name);
    check(paths.sort().join()===all.map(name=>base+"/"+name).join() && await walk.read()===null,"recursive sync");
}
const opened=await new Promise((resolve,reject)=>fs.opendir(base,{bufferSize:1},(e,d)=>e?reject(e):resolve(d)));
check(opened instanceof Dir && opened.path===base,"open callback");
const first=new Promise((resolve,reject)=>opened.read((e,d)=>e?reject(e):resolve(d)));
const reads=await Promise.all([first,opened.read(),opened.read()]);
check(reads[0].name!==reads[1].name && reads[2]===null,"queue");
await new Promise((resolve,reject)=>opened.close(e=>e?reject(e):resolve()));
check((await opened.read().catch(e=>e)).code==="ERR_DIR_CLOSED","closed read");
check((await opened.close().catch(e=>e)).code==="ERR_DIR_CLOSED","double close");
check((await opendir(base,{bufferSize:0}).catch(e=>e)).code==="ERR_OUT_OF_RANGE","size");
for (let i=0;i<12;i++) {
    const d=await opendir(base,{recursive:true,bufferSize:1});
    for await (const entry of d) if (entry.name==="more") break;
    check((await d.read().catch(e=>e)).code==="ERR_DIR_CLOSED","early break");
}
const slots=await Promise.all(Array.from({length:8},()=>opendir(base)));
check((await opendir(base).catch(e=>e)).code==="EAGAIN","limit");
throwsCode(()=>fs.opendirSync(base),"EAGAIN");
await Promise.all(slots.map(d=>d.close()));
for (let i=0;i<10;i++) throwsCode(()=>opendirSync(base+"/missing"),"ENOENT");
const dir=await opendir("/sd/scripts/dir-fixture",{bufferSize:7,encoding:"buffer"});
const seen=new Set();
for await (const entry of dir) {
    check(entry.isFile() && Buffer.isBuffer(entry.name),"sd type");
    seen.add(entry.name.toString());
}
{
    using mixed=fs.opendirSync("/sd/scripts/dir-fixture",{bufferSize:7,encoding:"buffer"});
    const expected=new Set(seen);
    for (let i=0;i<seen.size;i++) {
        const entry=i%2 ? await mixed.read() : mixed.readSync();
        check(Buffer.isBuffer(entry.name) && expected.delete(entry.name.toString()),"shared cursor");
    }
    check(!expected.size && mixed.readSync()===null && await mixed.read()===null,"shared eof");
    mixed.closeSync();
    throwsCode(()=>mixed.closeSync(),"ERR_DIR_CLOSED");
}
console.log("sync-dir-ok");
check(seen.size===193 && seen.has("item192.txt"),"batches "+seen.size);
const {cp,rm,readFile,stat} = fs.promises;
const dest="/sd/tree-copy/nested";
const recursive={recursive:true};
const code=p=>p.then(()=>"success",e=>e.code);
check(await code(cp(base,dest))==="ERR_FS_EISDIR","requires recursive");
check(await code(cp(base,base+"/new",recursive))==="ERR_FS_CP_EINVAL","descendant");
check(await code(cp(base+"/a.txt",base+"/deep/../a.txt"))==="ERR_FS_CP_EINVAL","identical");
await cp(base,dest,{recursive:true,filter:async path=>!path.endsWith("/deep")});
check((await readdir(dest)).join()==="a.txt","skip subtree");
check(await code(cp(dest,"/sd/TREE-COPY/nested/sub",recursive))==="ERR_FS_CP_EINVAL","FAT descendant");
await writeFile(dest+"/a.txt","old");
await cp(base,dest,{recursive:true,force:false});
check(await readFile(dest+"/a.txt","utf8")==="old","no replace");
check(await readFile(dest+"/deep/more/日本","utf8")==="B","cross volume");
check(await code(cp(base+"/a.txt",dest+"/a.txt",{force:false,errorOnExist:true}))==="ERR_FS_CP_EEXIST","exists");
check(await code(cp(base+"/a.txt",dest+"/a.txt",{mode:fs.constants.COPYFILE_EXCL}))==="EEXIST","exclusive");
check(await readFile(dest+"/a.txt","utf8")==="old","kept original");
await new Promise((resolve,reject)=>fs.cp(base,dest,recursive,e=>e?reject(e):resolve()));
check(await readFile(dest+"/a.txt","utf8")==="A","replace");
const deep=base+"/one"+"/two".repeat(10);
await mkdir(deep,recursive);
await writeFile(deep+"/file","deep");
await cp(base,dest,recursive);
check(await readFile(dest+deep.slice(base.length)+"/file","utf8")==="deep","deep copy");
check(await code(rm(dest))==="EISDIR","nonrecursive");
await new Promise((resolve,reject)=>fs.rm("/sd/tree-copy",recursive,e=>e?reject(e):resolve()));
check(await code(stat(dest))==="ENOENT","removed SD");
check(await code(rm(dest,recursive))==="ENOENT","missing");
await rm(dest,{recursive:true,force:true,maxRetries:1,retryDelay:1});
check(await code(rm("/tmp/..",recursive))==="EPERM","guard root");
await rm(base+"/one",recursive);
check((await readdir(base)).join()==="a.txt,deep","removed RAM");
console.log("tree-ok");
const {mkdtemp,realpath,mkdtempDisposable} = fs.promises;
check(await realpath(".")===process.cwd(),"cwd");
check(await realpath(new URL("file:///tmp/dir-test/a.txt"))===base+"/a.txt","url");
const input=Buffer.from(base+"/deep/../a.txt");
const pendingName=realpath(input,{encoding:"buffer"});
input.fill(0);
const bytes=await pendingName;
check(Buffer.isBuffer(bytes) && bytes.toString()===base+"/a.txt","buffer snapshot");
check(await code(realpath(base+"/missing/../a.txt"))==="ENOENT","missing component");
check(await code(realpath(base+"/a.txt/.."))==="ENOTDIR","file component");
check(await code(realpath(base+"/a.txt/"))==="ENOTDIR","trailing slash");
check(await code(mkdtemp(base+"/missing/tmp-"))==="ENOENT","missing parent");
check(await code(mkdtemp(base+"/bad-","unknown"))==="ERR_INVALID_ARG_VALUE","encoding");
check(await code(mkdtemp(Buffer.from([255])))==="ERR_INVALID_ARG_VALUE","invalid UTF-8");
let scoped;
try {
    await using directory=await mkdtempDisposable(base+"/scoped-");
    scoped=directory.path;
    const file=scoped+"/data";
    await writeFile(file,"old");
    {
        await using handle=await fs.promises.open(file,"w");
        await handle.writeFile("new");
        check(await readFile(file,"utf8")==="old","unpublished");
    }
    check(await readFile(file,"utf8")==="new","published on close");
    throw Error("scope-exit");
} catch (e) { if (e.message!=="scope-exit") throw e; }
check(await code(stat(scoped))==="ENOENT","exception cleanup");
check(await code(mkdtemp("bad\0path"))==="ERR_INVALID_ARG_VALUE","null byte");
const random=crypto.getRandomValues;
const occupied=base+"/job-aaaaaa";
await mkdir(occupied);
let draws=0;
try {
    crypto.getRandomValues = view=>view.fill(draws++);
    const unique=await mkdtemp(base+"/job-");
    check(unique===base+"/job-bbbbbb" && draws===2,"exclusive mkdir");
    await rm(unique,recursive);
} finally { crypto.getRandomValues=random; }
check((await stat(occupied)).isDirectory(),"collision preserved");
const dirs=await Promise.all(Array.from({length:4},()=>mkdtemp(base+"/job-")));
check(new Set(dirs).size===4 && dirs.every(d=>/job-[a-z0-9]{6}$/.test(d)),"parallel");
const sdTemp=await new Promise((resolve,reject)=>fs.mkdtemp("case-","buffer",
    (err,path)=>err?reject(err):resolve(path)));
check(Buffer.isBuffer(sdTemp),"callback buffer");
const full=await new Promise((resolve,reject)=>fs.realpath.native(sdTemp,
    (err,path)=>err?reject(err):resolve(path)));
check(full===process.cwd()+"/"+sdTemp.toString(),"relative name");
await rm(full,recursive);
const temp=await mkdtempDisposable(new URL("file:///sd/dispose-"),{encoding:"buffer"});
const tempPath=temp.path.toString();
await mkdir(tempPath+"/deep");
await writeFile(tempPath+"/deep/value","staged");
temp.path.fill(0);
await temp[Symbol.asyncDispose]();
check(await code(stat(tempPath))==="ENOENT","dispose original");
await rm(base,recursive);
await mkdir(base);
console.log("paths-ok");
await opendir(base); // worker also closes abandoned handles at VM shutdown
console.log("dir-ok",seen.size);
