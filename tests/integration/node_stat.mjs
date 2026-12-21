import fs,{promises as p,fstat,fstatSync,statSync,Stats,statfs,statfsSync} from "node:fs";
import {promisify} from "node:util";
import {join} from "node:path";
import {tmpdir} from "node:os";
const device=process.platform==="cardputeros";
function check(ok,what) { if (!ok) throw Error("stat "+what); }
for (const base of device ? ["/tmp","/sd"] : [tmpdir()]) {
    const root=await p.mkdtemp(join(base,"meta-")),path=join(root,"test");
    try {
        check(statSync(root).isDirectory() && !(await p.stat(root)).isFile(),"dir");
        const beforeSpace=await p.statfs(Buffer.from(root));
        check(beforeSpace.bsize>0 && beforeSpace.blocks>=beforeSpace.bfree &&
            beforeSpace.bfree>=beforeSpace.bavail,"capacity");
        check(await p.statfs(path).catch(e=>e.code)==="ENOENT","missing volume path");
        const sized=Buffer.alloc(16384,7);
        await p.writeFile(path,sized);
        const used=statfsSync(path);
        const volume=await promisify(statfs)(root,{bigint:true});
        for (const key of ["type","bsize","frsize","blocks","bfree","bavail","files","ffree"]) {
            check(typeof volume[key]==="bigint" && typeof used[key]==="number","volume "+key);
            if (device) check(volume[key]===BigInt(used[key]),"matching "+key);
        }
        if (device) {
            for (const [bad,code] of [["","ENOENT"],[path+"/","ENOTDIR"],[path+"/..","ENOTDIR"],[root+"/missing/..","ENOENT"]]) {
                check(await p.statfs(bad).catch(e=>e.code)===code,"bad path "+bad);
                let error;
                try { statfsSync(bad); } catch (e) { error=e; }
                check(error?.code===code,"sync bad path "+bad);
            }
            check(used.bsize===used.frsize && used.bfree===used.bavail,"units");
            check(base==="/tmp" ? used.type===0x858458f6 && used.bsize===1 :
                used.type===0x4d44 && used.bsize%512===0,"backend");
            check((beforeSpace.bavail-used.bavail)*used.bsize>=sized.length,"allocated");
            check(fs.statfsSync(new URL("file://"+path),{bigint:true}).blocks===volume.blocks,"URL");
        }
        await p.unlink(path);
        if (device) check((await p.statfs(root)).bavail===beforeSpace.bavail,"reclaimed");
        await p.writeFile(path,"first");
        const reader=await p.open(path);
        const plain=await reader.stat();
        check(plain instanceof Stats && plain.isFile() && !plain.isDirectory() &&
            !plain.isSocket() && !plain.isSymbolicLink() && !plain.isCharacterDevice() &&
            !plain.isBlockDevice() && !plain.isFIFO() && plain.size===5,"file");
        check(plain.mtime instanceof Date && plain.mtimeMs===statSync(path).mtimeMs,"mtime");
        const big=await promisify(fstat)(reader.fd,{bigint:true});
        check(big.size===5n && typeof big.mtimeMs==="bigint" && typeof big.mtimeNs==="bigint" &&
            big.mtimeNs/1000000n===big.mtimeMs && big.mtimeMs===statSync(path,{bigint:true}).mtimeMs,"big");
        check((await p.stat(path,{bigint:true})).size===5n && (await promisify(fs.stat)(path,{bigint:true})).size===5n,"paths");
        check((await reader.readFile("utf8"))==="first","cursor");
        const stale=reader.fd;
        await reader.close();
        check(await promisify(fstat)(stale).catch(e=>e.code)==="EBADF","closed");
        const writer=await p.open(path,"w+");
        await writer.write("abcdef");
        check((await writer.stat()).size===6 && (await promisify(fstat)(writer.fd)).size===6,"unflushed");
        await writer.truncate(3);
        check(fstatSync(writer.fd,{bigint:true}).size===3n,"truncate");
        if (device) check(statSync(path).size===5,"private");
        await writer.close();
        for (const mode of ["a","a+"]) {
            const before=statSync(path).size;
            const append=await p.open(path,mode);
            check(fstatSync(append.fd).size===before,"prefix "+mode);
            await append.write("xy");
            check((await append.stat()).size===before+2,"append "+mode);
            if (device) check(statSync(path).size===before,"unpublished suffix");
            await append.close();
        }
        if (device && base==="/tmp") {
            const kept=await p.open(path);
            await p.unlink(path);
            await p.writeFile(path,"new");
            check((await kept.stat()).size===7 && statSync(path).size===3,"unlinked handle");
            await kept.close();
        }
    } finally { await p.rm(root,{recursive:true}); }
}
console.log("stat-ok");
