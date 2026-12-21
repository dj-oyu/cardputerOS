// Synchronous path operations share the asynchronous worker's codecs and
// directory traversal. Only the calling VM waits for its own completion.
import {syncCall,pathInput,stats,writeFlags,copyFlags,openDescriptor} from "node:fs/promises";
import {descriptor,syncOperation,readParams,writeParams,validateBufferArray,validateBuffer} from "./file-handle.js";
import {pathKey} from "./fs-tree.js";
import {validateBoolean,validateObject} from "./validators.js";
import {local,parentPaths,resolved,volumeChecks,checkDir,volumeStats} from "./fs-paths.js";
import {Dir,optionsFor,listing,pathEncoding} from "./dir.js";
import {openCursorSync} from "node:fs/promises";
import {fileOptions,stringToFlags,constants,truncateLength} from "./file-handle.js";
import {join,dirname} from "node:path";

function pathOf(value,syscall) {
    const path=local(pathInput(value));
    if (!path) throw Object.assign(Error("ENOENT: "+syscall),{code:"ENOENT",errno:-2,path,syscall});
    return path;
}
function existsSync(input) {
    try { accessSync(input); return true; }
    catch { return false; }
}
function accessSync(input,mode=0) {
    if (mode!==constants.F_OK) throw new TypeError("Only existence checks supported");
    syncCall(11,"access",pathOf(input,"access"));
}
function statfsSync(input,options) {
    const {path,dirs}=volumeChecks(pathInput(input));
    for (const dir of dirs) checkDir(syncCall(7,"statfs",dir),path);
    return volumeStats(syncCall(31,"statfs",path),options?.bigint);
}
function statSync(input,options) {
    try { return stats(syncCall(7,"stat",pathOf(input,"stat")),options); }
    catch (err) {
        if (options?.throwIfNoEntry===false && err.code==="ENOENT") return undefined;
        throw err;
    }
}
function readFileSync(input,options) {
    const {encoding,flag}=fileOptions(options,"r");
    if (typeof input==="number") {
        const chunks=[];
        for (;;) {
            const chunk=Buffer.alloc(65536);
            const n=readSync(input,chunk);
            if (!n) break;
            chunks.push(chunk.subarray(0,n));
            if (n<chunk.length) break;
        }
        const bytes=chunks.length===1 ? chunks[0] : Buffer.concat(chunks);
        return encoding ? bytes.toString(encoding) : bytes;
    }
    if (stringToFlags(flag)!==constants.O_RDONLY) throw new TypeError("Expected read-only file");
    const path=pathOf(input,"open");
    if (encoding && /^utf-?8$/i.test(encoding)) return syncCall(1,"open",path);
    const data=Object.setPrototypeOf(syncCall(0,"open",path),Buffer.prototype);
    return encoding ? data.toString(encoding) : data;
}
function readdirSync(input,options) {
    const list=listing(pathOf(input,"scandir"),options,join);
    for (let i=0;i<list.dirs.length;i++) {
        const entries=syncCall(6,"scandir",list.dirs[i]);
        for (let n=0;n<entries.length;n+=2) list.add(i,entries[n],entries[n+1]);
    }
    return list.finish();
}
function realpathSync(input,options) {
    const path=pathOf(input,"realpath"), encoding=pathEncoding(options);
    for (const parent of parentPaths(path)) {
        if (!syncCall(7,"realpath",parent)[1])
            throw Object.assign(Error("ENOTDIR: realpath "+path),{code:"ENOTDIR",errno:-20,path,syscall:"realpath"});
    }
    return resolved(path,syncCall(7,"realpath",path)[1],encoding);
}
function write(input,data,options,defaultFlag) {
    const {encoding,flag}=fileOptions(options,defaultFlag);
    if (options?.flush!=null) validateBoolean(options.flush,"options.flush");
    const bits=writeFlags(flag);
    if (typeof data==="string") data=Buffer.from(data,encoding || "utf8");
    else if (ArrayBuffer.isView(data)) data=new Uint8Array(data.buffer,data.byteOffset,data.byteLength);
    else throw Object.assign(new TypeError("Expected string or ArrayBufferView"),{code:"ERR_INVALID_ARG_TYPE"});
    if (typeof input==="number") {
        writeSync(input,data);
        if (options?.flush) fsyncSync(input);
    } else syncCall(bits & constants.O_APPEND ? 3 : 2,"open",pathOf(input,"open"),data,bits);
}
function writeFileSync(path,data,options) { write(path,data,options,"w"); }
function appendFileSync(path,data,options) { write(path,data,options,"a"); }
function truncateSync(path,len) { syncCall(24,"truncate",pathOf(path,"truncate"),truncateLength(len)); }
function unlinkSync(path) { syncCall(8,"unlink",pathOf(path,"unlink")); }
function rmdirSync(path) { syncCall(9,"rmdir",pathOf(path,"rmdir")); }
function pair(op,syscall,source,target,mode) {
    const src=pathOf(source,syscall),dest=pathOf(target,syscall);
    const flags=op===25 ? copyFlags(src,dest,mode) : undefined;
    try { syncCall(op,syscall,src,dest,flags); }
    catch (err) { err.dest=dest; throw err; }
}
function copyFileSync(src,dest,mode) { pair(25,"copyfile",src,dest,mode); }
function renameSync(src,dest) { pair(10,"rename",src,dest); }
function mkdirSync(input,options) {
    const path=pathOf(input,"mkdir");
    if (options!==undefined) validateObject(options,"options");
    if (options?.mode!=null) throw new TypeError("No file permissions");
    if (options?.recursive!==undefined) validateBoolean(options.recursive,"options.recursive");
    if (!options?.recursive) return syncCall(4,"mkdir",path);
    const pending=[];
    for (let part=path;;part=dirname(part)) {
        const st=statSync(part,{throwIfNoEntry:false});
        if (st?.isDirectory()) break;
        pending.push(part);
        if (st || dirname(part)===part) break;
    }
    let first;
    while (pending.length) {
        const part=pending.pop();
        try { syncCall(4,"mkdir",part); first ??= part; }
        catch (err) {
            if (err.code!=="EEXIST" || !statSync(part).isDirectory()) throw err;
        }
    }
    return first;
}
function rmSync(input,options={}) {
    const path=pathOf(input,"rm");
    validateObject(options,"options");
    const {recursive=false,force=false}=options;
    validateBoolean(recursive,"options.recursive");
    validateBoolean(force,"options.force");
    if (options.maxRetries) throw new TypeError("Synchronous retries unavailable");
    if (recursive && pathKey(path,"rm")==="/") throw Object.assign(Error("EPERM: rm"),{code:"EPERM",path});
    function remove(current,root) {
        try {
            if (!recursive || !statSync(current).isDirectory()) return unlinkSync(current);
            // As in async rm, reject mounts before visiting children.
            try { return rmdirSync(current); }
            catch (err) { if (err.code!=="EBUSY") throw err; }
            for (const name of readdirSync(current)) remove(join(current,name),false);
            rmdirSync(current);
        } catch (err) {
            if (err.code!=="ENOENT" || (root && !force)) throw err;
        }
    }
    remove(path,true);
}
function openSync(path,flags="r",mode) {
    if (mode!=null) throw new TypeError("No file permissions");
    return openDescriptor(pathOf(path,"open"),stringToFlags(flags));
}
function run(fd,method,operation) {
    return descriptor(fd,method)[syncOperation](method,operation);
}
function closeSync(fd) {
    run(fd,"close",(io,commit)=>syncCall(io.reader ? 18 : io.closeOp(commit),"close",io.slot));
}
function fsyncSync(fd) { run(fd,"sync",io=>syncCall(io.reader ? 22 : 21,"fsync",io.slot)); }
function fstatSync(fd,options) {
    return run(fd,"stat",io=>stats(syncCall(io.reader ? 29 : 30,"fstat",io.slot),options));
}
const fdatasyncSync=fsyncSync;
function ftruncateSync(fd,len) {
    run(fd,"truncate",io=>{
        syncCall(23,"ftruncate",io.slot,truncateLength(len));
        io.markDirty();
    });
}
// Node fs.readSync/writeSync overloads use the FileHandle argument checks.
// Each view is lent directly to the worker until the synchronous call returns.
function transfer(io,writing,bytes,position) {
    const positioned=position!=null && position!==-1;
    const size=bytes.byteLength;
    if (writing && positioned && !io.append && position+size>0xffffffff)
        throw Object.assign(new RangeError("Write exceeds FAT32 file size"),{code:"EFBIG"});
    if (writing && size) io.markDirty();
    let total=0;
    while (total<size) {
        const length=Math.min(size-total,writing ? 16384 : 65536);
        const part=new Uint8Array(bytes.buffer,bytes.byteOffset+total,length);
        const pos=positioned ? (writing && io.append ? 0 : position+total) : undefined;
        if (writing) {
            syncCall(13,"write",io.slot,part,pos);
            total+=length;
        } else {
            const n=syncCall(io.reader ? 17 : 20,"read",io.slot,part,pos);
            total+=n;
            if (n<length) break;
        }
    }
    return total;
}
function readSync(fd,buffer,...args) {
    return run(fd,"read",io=>{
        validateBuffer(buffer);
        const {offset,length,position}=readParams(buffer,...args);
        return transfer(io,false,new Uint8Array(buffer.buffer,buffer.byteOffset+offset,length),position);
    });
}
function writeSync(fd,...args) {
    return run(fd,"write",io=>{
        const {bytes,position}=writeParams(...args);
        return transfer(io,true,bytes,position);
    });
}
function vector(fd,writing,buffers,position) {
    return run(fd,writing ? "write" : "read",io=>{
        let total=0;
        for (const view of validateBufferArray(buffers)) {
            const pos=typeof position!=="number" || position===-1 ? null : position+total;
            const {bytes}=writeParams(view,0,view.byteLength,pos);
            const n=transfer(io,writing,bytes,pos);
            total+=n;
            if (n<view.byteLength) break;
        }
        return total;
    });
}
function readvSync(fd,buffers,position) { return vector(fd,false,buffers,position); }
function writevSync(fd,buffers,position) { return vector(fd,true,buffers,position); }
function opendirSync(input,options) {
    const path=pathOf(input,"opendir"), opts=optionsFor(options);
    if (opts.recursive) opts.join=join;
    return new Dir(openCursorSync(path),path,opts);
}
export default {opendirSync,openSync,closeSync,readSync,writeSync,readvSync,writevSync,fsyncSync,fdatasyncSync,ftruncateSync,
    readFileSync,statSync,statfsSync,fstatSync,existsSync,accessSync,readdirSync,realpathSync,
    writeFileSync,appendFileSync,truncateSync,unlinkSync,rmdirSync,copyFileSync,renameSync,mkdirSync,rmSync};
