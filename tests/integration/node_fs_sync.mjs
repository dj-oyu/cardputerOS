import fs,{existsSync,readFileSync,statSync,readdirSync,realpathSync,accessSync} from "node:fs";
import {join} from "node:path";
import {pathToFileURL} from "node:url";
import {tmpdir} from "node:os";
const p=fs.promises;
const device=process.platform==="cardputeros";
function check(ok,label) { if (!ok) throw Error("sync fs "+label); }
function expect(fn,code) {
    try { fn(); } catch(err) { if (err.code===code) return; throw err; }
    throw Error("expected "+code);
}
// Open before the first async request. The same descriptor and offset must
// survive the transition to queued file operations.
const early=fs.openSync(import.meta.filename,"r");
const first=Buffer.alloc(6);
check(fs.readSync(early,first,0,3,null)===3,"inline read");
const dir=await p.mkdtemp(join(tmpdir(),"syn-"));
check(fs.readSync(early,first,3,3,null)===3 && first.toString()==="import","handoff");
fs.closeSync(early);
try {
    const file=join(dir,"text"), sub=join(dir,"sub"), absent=join(dir,"absent");
    await p.mkdir(sub);
    await p.writeFile(join(sub,"empty"),"");
    const text="日本語 😀";
    await p.writeFile(file,text);
    check(!existsSync(absent) && !existsSync("bad\0name") && existsSync(dir),"exists");
    check(statSync(absent,{throwIfNoEntry:false})===undefined,"optional stat");
    expect(()=>accessSync(absent),"ENOENT");
    expect(()=>readFileSync(absent),"ENOENT");
    expect(()=>statSync(absent),"ENOENT");
    const stat=statSync(file);
    check(stat.isFile() && stat.size===Buffer.byteLength(text) && stat.mtime instanceof Date,"file");
    check(statSync(dir).isDirectory() && accessSync(file,fs.constants.F_OK)===undefined,"dir");
    check(fs.readFileSync===readFileSync && readFileSync(pathToFileURL(file),"utf8")===text &&
          readFileSync(file,{encoding:"utf-8",flag:"r"})===text,"text");
    const bytes=readFileSync(Buffer.from(file));
    check(Buffer.isBuffer(bytes) && bytes.equals(Buffer.from(text)) &&
        bytes.toString("base64")===readFileSync(file,"base64"),"bytes");
    check(readFileSync(join(sub,"empty")).length===0,"empty");
    check(realpathSync.native(sub+"/../text","buffer").equals(Buffer.from(realpathSync.native(file))),"resolved");
    check(readdirSync(dir).sort().join()==="sub,text","list");
    const entries=readdirSync(dir,{recursive:true,withFileTypes:true,encoding:"buffer"});
    check(entries.length===3 && entries.some(e=>e.isDirectory() && e.name.toString()==="sub") &&
        entries.some(e=>e.isFile() && e.name.toString()==="empty" && Buffer.isBuffer(e.name)),"entries");
    const large=Buffer.alloc(65539,65);
    await p.writeFile(file,large);
    let settled=0;
    const jobs=Array.from({length:64},()=>p.stat(file).then(s=>{settled++;return s.size;}));
    queueMicrotask(()=>settled++);
    const snapshot=readFileSync(file);
    check(snapshot.equals(large) && settled===0,"no reentry");
    check((await Promise.all(jobs)).every(n=>n===65539) && settled===65,"all completions");
    const tree=join(dir,"tree"),nested=join(tree,"nested");
    check(fs.mkdirSync(nested,{recursive:true}).endsWith(tree) && fs.mkdirSync(nested,{recursive:true})===undefined,"mkdir");
    const a=join(nested,"a"),b=join(nested,"b"),c=join(nested,"c");
    const view=new DataView(large.buffer,large.byteOffset+1,65537);
    fs.writeFileSync(pathToFileURL(a),view,{flag:"wx",flush:true});
    large[1]=66;
    check(statSync(a).size===65537 && readFileSync(a)[0]===65,"view");
    large[1]=65;
    fs.copyFileSync(Buffer.from(a),b,fs.constants.COPYFILE_EXCL);
    fs.writeFileSync(a,"414243","hex");
    expect(()=>fs.copyFileSync(b,a,fs.constants.COPYFILE_EXCL),"EEXIST");
    expect(()=>fs.appendFileSync(a,"oops",{flag:"ax"}),"EEXIST");
    expect(()=>fs.writeFileSync(a,"oops",{flag:"wx"}),"EEXIST");
    check(readFileSync(a,"utf8")==="ABC","exclusive preserves");
    fs.writeFileSync(a,"X",{flag:"r+"});
    fs.appendFileSync(a,"RA==","base64");
    fs.writeFileSync(a,"東",{flag:"a+"});
    check((await p.readFile(a,"utf8"))==="XBCD東","update and append");
    fs.truncateSync(a,4);
    fs.renameSync(a,c);
    check(!existsSync(a) && readFileSync(c,"utf8")==="XBCD","truncate and rename");
    fs.unlinkSync(c);
    fs.writeFileSync(c,"");
    check(statSync(c).size===0,"empty write");
    fs.rmSync(tree,{recursive:true});
    fs.rmSync(tree,{recursive:true,force:true});
    check(!existsSync(tree),"remove");
    const fd=fs.openSync(absent,"w+");
    check(fs.writeSync(fd,large)===large.length,"large write");
    check(fs.writevSync(fd,[Buffer.from("BC"),Buffer.from("D")],1)===3,"vector patch");
    fs.writeFileSync(fd,"!");
    fs.fdatasyncSync(fd);
    if (device) check(!existsSync(absent),"fd flush private");
    const received=Buffer.alloc(65542,95);
    check(fs.readSync(fd,received,1,65540,0)===65540 && received.toString("ascii",0,5)==="_ABCD" &&
        received.toString("ascii",65540)==="!_","direct read");
    fs.ftruncateSync(fd,4);
    fs.fsyncSync(fd);
    fs.closeSync(fd);
    expect(()=>fs.closeSync(fd),"EBADF");
    const rd=fs.openSync(absent,"r");
    const parts=[Buffer.alloc(1),Buffer.alloc(2)];
    check(fs.readvSync(rd,parts)===3 && Buffer.concat(parts).toString()==="ABC","scatter");
    check(fs.readFileSync(rd,"utf8")==="D","fd cursor");
    await new Promise((resolve,reject)=>fs.close(rd,e=>e ? reject(e) : resolve()));
    const mixed=await p.open(absent,"r+");
    const pending=mixed.write("X",0);
    if (device) expect(()=>fs.closeSync(mixed.fd),"EBUSY");
    await pending;
    check(fs.writeSync(mixed.fd,"Y",1)===1,"mixed");
    await mixed.close();
    check(readFileSync(absent,"utf8")==="XYCD","shared staging");
    if (device) {
        const failed=fs.openSync(absent,"w");
        fs.writeSync(failed,"partial");
        expect(()=>fs.writeSync(failed,"x",0xffffffff),"EFBIG");
        expect(()=>fs.closeSync(failed),"EFBIG");
        check(readFileSync(absent,"utf8")==="XYCD","failed fd rollback");
    }
    if (device) {
        const writer=await p.open(file,"w");
        await writer.write("partial");
        await writer.sync();
        check(readFileSync(file).equals(large) && statSync(file).size===65539,"unpublished");
        await writer.write(" done");
        await writer.close();
        check(readFileSync(file,"utf8")==="partial done","published");
    }
} finally {
    await p.rm(dir,{recursive:true});
}
console.log("sync-fs-ok");
