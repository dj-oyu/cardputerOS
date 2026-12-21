import promises,{Stats} from "node:fs/promises";
import {WriteStream} from "./write-stream.js";
import {ReadStream} from "./read-stream.js";
import {Dir,Dirent} from "./dir.js";
export {ReadStream,WriteStream,Dir,Dirent,Stats};
export const createReadStream = (path, options) => new ReadStream(path,options);
import {callbackify,customPromisifyArgs} from "./callbacks.js";
import {descriptor} from "./file-handle.js";
import {validateFunction,validateInteger,validateObject,ERR_INVALID_ARG_TYPE} from "./validators.js";
import {pathInput} from "node:fs/promises";
const fileBlob=globalThis.__czFileBlob;
delete globalThis.__czFileBlob;
// Node fs.openAsBlob validates synchronously and returns a Promise.
export function openAsBlob(path,options={}) {
    validateObject(options,"options");
    const {type=""}=options;
    if (typeof type!=="string") throw new ERR_INVALID_ARG_TYPE("options.type","string");
    const input=pathInput(path);
    return import("./file-blob.js").then(module=>module.openBlob(input,type,fileBlob));
}
export {promises};
export const {constants} = promises;
export const createWriteStream = (path, options) => new WriteStream(path,options);
// The same FileHandle queue serves fs.promises and callback users. Resolve
// the descriptor before yielding, so a following close waits for this call.
const callbacks = Object.fromEntries(Object.entries(promises).filter(([k,fn])=>k!=="open" && k!=="mkdtempDisposable" && typeof fn==="function")
    .map(([k,fn])=>[k,callbackify(["readFile","writeFile","appendFile"].includes(k)
        ? async (path,...args)=>typeof path==="number" ? descriptor(path,k)[k](...args) : fn(path,...args)
        : fn)]));
export const open=callbackify(async (path,flags,mode)=>(await promises.open(path,flags,mode)).fd);
function defaultCloseCallback(err) { if (err!=null) throw err; }
const closeFd=callbackify(async fd=>descriptor(fd,"close").close());
export function close(fd,callback=defaultCloseCallback) { closeFd(fd,callback); }
export const fsync=callbackify(async fd=>descriptor(fd,"fsync").sync());
export const fstat=callbackify(async (fd,options)=>descriptor(fd,"fstat").stat(options));
export const fdatasync=callbackify(async fd=>descriptor(fd,"fdatasync").datasync());
export const ftruncate=callbackify(async (fd,len)=>descriptor(fd,"ftruncate").truncate(len));

// Node fs.read/write and readv/writev return the original view(s) as
// the third callback argument. Use util.promisify's named-result hook.
function transfer(method,count,field,resultField=field) {
    function io(fd,...args) {
        validateInteger(fd,"fd",0);
        const cb=args.pop();
        validateFunction(cb,"cb");
        const buffer=method==="read" && !ArrayBuffer.isView(args[0]) ? args[0]?.buffer : args[0];
        const fail=err=>process.nextTick(cb,err,0,buffer);
        try {
            descriptor(fd,method)[method](...args).then(
                result=>process.nextTick(cb,null,result[count],result[field]),fail);
        } catch (e) { fail(e); }
    }
    Object.defineProperty(io,customPromisifyArgs,{value:[count,resultField]});
    return io;
}
export const read=transfer("read","bytesRead","buffer");
export const write=transfer("write","bytesWritten","buffer");
export const readv=transfer("readv","bytesRead","buffers");
export const writev=transfer("writev","bytesWritten","buffers","buffer");
export const {truncate, cp, copyFile, readFile, writeFile, appendFile, mkdir, opendir, readdir, stat, statfs, unlink,
              rm, rmdir, rename, access, realpath, mkdtemp} = callbacks;
realpath.native = realpath;
let sync;
const lazySync=name=>(...args)=>(sync ??= import.meta.sync())[name](...args);
export const fstatSync=lazySync("fstatSync"),readFileSync=lazySync("readFileSync"),existsSync=lazySync("existsSync"),
    statSync=lazySync("statSync"),statfsSync=lazySync("statfsSync"),accessSync=lazySync("accessSync"),
    realpathSync=lazySync("realpathSync"),readdirSync=lazySync("readdirSync");
realpathSync.native=realpathSync;
export const openSync=lazySync("openSync"),
    opendirSync=lazySync("opendirSync"),
    closeSync=lazySync("closeSync"),
    readSync=lazySync("readSync"),
    writeSync=lazySync("writeSync"),
    readvSync=lazySync("readvSync"),
    writevSync=lazySync("writevSync"),
    fsyncSync=lazySync("fsyncSync"),
    fdatasyncSync=lazySync("fdatasyncSync"),
    ftruncateSync=lazySync("ftruncateSync");
export const writeFileSync=lazySync("writeFileSync"),
    appendFileSync=lazySync("appendFileSync"),
    truncateSync=lazySync("truncateSync"),
    unlinkSync=lazySync("unlinkSync"),
    rmdirSync=lazySync("rmdirSync"),
    copyFileSync=lazySync("copyFileSync"),
    renameSync=lazySync("renameSync"),
    mkdirSync=lazySync("mkdirSync"),
    rmSync=lazySync("rmSync");
export default {promises, constants, Dir, Dirent, ReadStream, WriteStream, createReadStream, createWriteStream, openAsBlob,
    Stats,fstat,fstatSync,statfsSync,
    readFileSync,existsSync,statSync,accessSync,realpathSync,readdirSync,opendirSync,
    openSync,closeSync,readSync,writeSync,readvSync,writevSync,fsyncSync,fdatasyncSync,ftruncateSync,
    writeFileSync,appendFileSync,truncateSync,unlinkSync,rmdirSync,copyFileSync,renameSync,mkdirSync,rmSync,
    open,close,read,write,readv,writev,fsync,fdatasync,ftruncate,...callbacks};
