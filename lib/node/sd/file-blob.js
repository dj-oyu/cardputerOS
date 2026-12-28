// Keep file ranges lazy. No open reader is retained by an idle Blob.
// Each consumption reopens a range at its own cursor on the FS worker.
import {openReader,realpath} from "node:fs/promises";

function unreadable() {
    return new DOMException("The blob could not be read","NotReadableError");
}
function index(value,length,fallback) {
    if (value===undefined) return fallback;
    const n=Math.trunc(+value) || 0;
    return n<0 ? Math.max(0,length+n) : Math.min(n,length);
}
function validate(part,[size,,mtime,tag]) {
    if (size!==part.size || mtime!==part.mtime || tag!==part.tag) throw unreadable();
}

class FileParts {
    constructor(parts,length) {
        this.parts=parts;
        this.length=length;
    }
    combine(views,length) {
        const parts=[];
        for (const view of views) {
            if (view instanceof FileParts) {
                for (const part of view.parts) parts.push(part);
            } else if (view.length) parts.push(new Uint8Array(view));
        }
        return new FileParts(parts,length);
    }
    subarray(start,end) {
        const from=index(start,this.length,0),to=index(end,this.length,this.length);
        let pos=0;
        const parts=[];
        for (const part of this.parts) {
            if (pos>=to) break;
            const a=Math.max(0,from-pos),b=Math.min(part.length,to-pos);
            if (a<b) parts.push(part instanceof Uint8Array ? part.subarray(a,b) :
                {...part,offset:part.offset+a,length:b-a});
            pos+=part.length;
        }
        return new FileParts(parts,Math.max(0,to-from));
    }
    async *blocks() {
        for (const part of this.parts) {
            if (part instanceof Uint8Array) {
                for (let at=0;at<part.length;at+=16384) yield part.slice(at,at+16384);
                continue;
            }
            let reader;
            try {
                reader=await openReader(part.path,part.offset);
                validate(part,await reader.signature());
                let left=part.length;
                while (left) {
                    const block=await reader.read(Math.min(16384,left));
                    if (!block.length) throw unreadable();
                    // FAT locks open readers against writers. RAM files
                    // may change in place, so check before exposing bytes.
                    if (!part.locked) validate(part,await reader.signature());
                    left-=block.length;
                    yield block;
                }
            } catch (error) {
                if (error?.code==="EAGAIN" || error?.code==="ENOMEM") throw error;
                throw unreadable();
            } finally {
                await reader?.close();
            }
        }
    }
}

export async function openBlob(input,type,create) {
    const path=await realpath(input);
    const reader=await openReader(path,0);
    try {
        const [size,,mtime,tag]=await reader.signature();
        const locked=path.startsWith("/sd/");
        return create(new FileParts([{path,size,mtime,tag,locked,offset:0,length:size}],size),type);
    } finally {
        await reader.close();
    }
}
