((runtime, queues, now, cwd, entry, heap, io) => {
    // Use the same fallback symbols as node:events for disposal of abort listeners.
    for (const name of ["dispose", "asyncDispose"]) {
        if (Symbol[name] === undefined)
            Object.defineProperty(Symbol, name, {value:Symbol.for("nodejs." + name)});
    }
    const frame = globalThis.__oxideFrame = function(next) {
        return io(-26,arguments.length!==0,next);
    };
    globalThis.__oxideArgvStart = entry === undefined ? 1 : 2;
    const argv = entry === undefined ? ["node"] : ["node", entry];
    for (let i=0;;i++) {
        const value=io(-20,i);
        if (value===undefined) break;
        argv.push(value);
    }
    let reading=false;
    globalThis.__oxideTTY = arg => {
        if (typeof arg==="boolean") reading=arg;
        io(-19,arg);
    };
    globalThis.__oxideExit = code => io(-21,code|0);
    const ops = Object.create(null);
    ["tcpReady","connect","listen","accept","status","read","write","end","close","abort",
     "ref","unref","local","peer","tlsClient","tlsServer","handshake","checked","pool","reuse",
     "dnsServer","lookup","resolved","udpBind","port","udpRead","udpPeer","udpSend",
     "udpLoop","udpTTL","udpMulticastTTL","udpInterface","udpJoin","udpLeave"]
        .forEach((name, i) => { ops[name] = i; });
    globalThis.__zlib = (handle, src, dst, finish) => {
        const result = io(-17, handle, src, dst, finish);
        if (typeof handle === "number" || src === undefined) return result;
        return {read:result & 32767, written:(result >>> 15) & 32767, done:!!(result >>> 30)};
    };
    let sender;
    function socketIO(op, id, a, b, data) {
        if (op === "udpRead") {
            sender ??= new Uint8Array(6);
            const packet = io(-9,ops.udpRead,id,undefined,undefined,sender.buffer);
            if (typeof packet === "number") return packet || null;
            const [a,b,c,d,lo,hi] = sender;
            return [new Uint8Array(packet),a+"."+b+"."+c+"."+d,lo+256*hi];
        }
        if (op === "udpBind" || op === "udpSend" || op === "udpPeer")
            return io(-9,ops[op],id,a,undefined,data,Number(b));
        if (op === "udpTTL" || op === "udpLoop" || op === "udpMulticastTTL")
            return io(-9,ops[op],id,undefined,undefined,undefined,a);
        if (op === "dnsServer") {
            const ip = io(-9,ops.dnsServer,id);
            return typeof ip === "string" ? ip : ip === 0 ? null : undefined;
        }
        if (op === "crypto") {
            const result = io(-11,id,a,b);
            return id === 2 ? new Uint8Array(result) : result;
        }
        if (op === "httpScan") return io(-10,id,a);
        if (op === "encode") return new Uint8Array(io(-1,id));
        if (op === "tcpReady") return io(-9,0,0) >>> 0;
        if (op === "write") return io(-9,ops.write,id,b ? a.subarray(b) : a);
        if (ops[op] === undefined) return -38;
        const value = io(-9,ops[op],id,a,b);
        if (op === "read") return value === 65536 ? null :
            typeof value === "number" ? value : new Uint8Array(value);
        if (op === "local" || op === "peer") {
            if (!value) return;
            const [address, port] = value.split(":");
            return {address, port:Number(port)};
        }
        return value;
    }
    const dispatch = runtime(null, now, argv, cwd, null, frame, socketIO);
    globalThis.__heap = heap;
    const rss=()=>io(-25,0);
    process.memoryUsage=Object.assign(()=>{
        const resident=rss(), arrayBuffers=io(-25,4);
        return {rss:resident, heapTotal:resident-arrayBuffers,
                heapUsed:Math.max(0,io(-25,5)-arrayBuffers), external:arrayBuffers,
                arrayBuffers, peakRss:io(-25,1), memoryLimit:io(-25,2),
                ioBytes:io(-25,3), arenaBytes:io(-25,6)};
    },{rss});
    globalThis.__oxideWidth = s => io(-23,String(s));
    globalThis.__oxidePrint = console.log.bind(console);
    globalThis.__wsFrame = (input,op) => {
        const result=io(-24,input,op);
        return op>0 ? new Uint8Array(result) : result;
    };
    globalThis.__nodeExtraKeys = (value,symbols) => io(-22,value,symbols) ??
        Reflect.ownKeys(value).filter(key => (symbols || typeof key==="string") &&
            Object.prototype.propertyIsEnumerable.call(value,key));
    globalThis.__oxideType = (value, name) => io(-18, value, name);

    if (typeof DOMException === "undefined") {
        const codes = Object.create(null);
        globalThis.DOMException = class DOMException extends Error {
            constructor(message = "", name = "Error") {
                super(message);
                this.name = name;
                this.code = codes[name] || 0;
            }
        };
        const names = ["IndexSize","DOMStringSize","HierarchyRequest","WrongDocument",
            "InvalidCharacter","NoDataAllowed","NoModificationAllowed","NotFound","NotSupported",
            "InUseAttribute","InvalidState","Syntax","InvalidModification","Namespace","InvalidAccess",
            "Validation","TypeMismatch","Security","Network","Abort","URLMismatch","QuotaExceeded",
            "Timeout","InvalidNodeType","DataClone"];
        names.forEach((name,i)=>{
            const key = name.replace(/([a-z])([A-Z])/g,"$1_$2").toUpperCase()
                .replace("IN_USE","INUSE").replace("URLMISMATCH","URL_MISMATCH") + "_ERR";
            codes[name+"Error"]=i+1;
            for (const obj of [DOMException,DOMException.prototype])
                Object.defineProperty(obj,key,{value:i+1,enumerable:true});
        });
    }
    let pending = false;
    const drain = queues(() => { pending = true; }, frame);
    const enqueue = Promise.prototype.then.bind(Promise.resolve());
    globalThis.queueMicrotask = fn => {
        if (typeof fn !== "function") throw new TypeError("Expected a callback");
        enqueue(() => { fn(); });
    };
    const decode = (b, mode = 0) => io([-2,-5,-6,-7][mode],b);
    globalThis.__validText = (b, ascii) => io(ascii ? -3 : -4, b);
    const evalScript = eval;
    const base64 = text => new Uint8Array(io(-16,text));
    function encoded(text, mode, limit) {
        switch (mode) {
        case 0: return new Uint8Array(io(-12,text,limit,0));
        case 1: case 2: return new Uint8Array(io(-12,text,limit,mode));
        case 3: return Buffer.from(text.slice(0,limit*2),"hex");
        case 4: return base64(text);
        }
    }
    globalThis.__bytes = {
        loadNumbers: () => evalScript(io(-13)),
        base64,
        search: (a,b,start,end,forward,wide) => io(-14,a,b,start,end,forward,wide),
        swap: (b,width) => io(-15,b,width),
        writeText(dst,text,at,limit,mode,report) {
            const bytes=encoded(text,mode,limit);
            let n=Math.min(limit,bytes.length);
            if (mode===2) n-=n%2;
            if (mode===0) while ((bytes[n]&192)===128) n--;
            dst.set(bytes.subarray(0,n),at);
            return report ? {read:decode(bytes.subarray(0,n)).length,written:n} : n;
        },
        fillPattern(dst,value,at,length,mode) {
            const bytes=typeof value==="string" ? encoded(value,mode,length) : value;
            let n=Math.min(length,bytes.length);
            if (!n) return false;
            dst.set(bytes.subarray(0,n),at);
            while (n<length) {
                const size=Math.min(n,length-n);
                dst.copyWithin(at+n,at,at+size);
                n+=size;
            }
            return true;
        },
        encode(s, measure) {
            const value = io(-1, s, measure);
            return measure ? value : new Uint8Array(value);
        },
        decode, compare: (a,b) => io(-8,a,b),
    };
    // HTML uses the standard alphabet and rejects malformed padding.
    function invalid64() { throw new DOMException("Invalid character","InvalidCharacterError"); }
    globalThis.atob = input => {
        const s=String(input).replace(/[\t\n\f\r ]/g,"");
        if (s.length%4===1 || (s.includes("=") && s.length%4) || !/^[A-Za-z0-9+/]*={0,2}$/.test(s))
            invalid64();
        try { return decode(Uint8Array.fromBase64(s),3); }
        catch(e) { if(e instanceof SyntaxError) invalid64(); throw e; }
    };
    globalThis.btoa = input => {
        const s=String(input);
        if (/[^\x00-\xff]/.test(s)) invalid64();
        return encoded(s,1,s.length).toBase64();
    };
    const requests = new Map();
    let next = 0;
    const packs = new Map();
    globalThis.__nodePack = (slot, bytes, at) => {
        let pack = packs.get(slot);
        if (!pack) packs.set(slot, pack = {bytes:new Uint8Array(16384), used:0});
        const part = bytes.subarray(at,at+16384-pack.used);
        pack.bytes.set(part,pack.used);
        return pack.used += part.length;
    };
    globalThis.__nodeFSSync = (...args) => submit(true,...args);
    globalThis.__nodeFS = (...args) => submit(false,...args);
    function submit(sync, op, path, extra, position) {
        const id = sync ? -1 : (next = (next + 1) & 0x7fffffff);
        let slot = 0, offset = position ?? 0, data, dest;
        if (op === 12 || op === 16 || op === 26) slot = extra;
        else if (op >= 13 && op !== 24 && op !== 25 && op !== 31) slot = path;
        if (op === 10 || op === 25) dest = extra;
        if (op === 27 || op === 23 || op === 24) offset = extra;
        if (op === 13 || op === 17 || op === 20) offset = position ?? -1;
        if (op === 2 || op === 3 || op === 13 || op === 17 || op === 20) data = extra;
        if (op === 13 && data === undefined) {
            const pack = packs.get(slot);
            if (!pack?.used) return -22;
            data = pack.bytes.subarray(0,pack.used);
            pack.used = 0;
        }
        if (op === 14 || op === 15 || op === 19) packs.delete(slot);
        const readInto = sync && (op === 17 || op === 20);
        const rc = io(op, id, path, dest, slot, offset, readInto ? data.length : data);
        if (sync) {
            if (typeof rc === "number") return rc;
            if (readInto) {
                const part=new Uint8Array(rc);
                data.set(part);
                return part.length;
            }
            if (op === 7 || op >= 29) return unpack(op,undefined,true,...new Float64Array(rc));
            return unpack(op,rc,true);
        }
        if (rc) return rc;
        return new Promise(resolve => requests.set(id, resolve));
    };
    function finish(id, op, rc, buffer, a, b, c, d) {
        const resolve = requests.get(id);
        requests.delete(id);
        resolve(rc || unpack(op,buffer,false,a,b,c,d));
    }
    function unpack(op,buffer,sync,a,b,c,d) {
        switch (op) {
        case 0: case 17: case 20: return new Uint8Array(buffer);
        case 1: return decode(new Uint8Array(buffer));
        case 7: case 30: return [a,!!b,c];
        case 29: return [a,!!b,c,d];
        case 31: return [a,b,c,d];
        case 6: case 27: {
            const names = [], bytes = new Uint8Array(buffer);
            for (let at = 0; at < bytes.length;) {
                const dir = bytes[at++] !== 0;
                const end = bytes.indexOf(0,at);
                if (end < 0) return -5;
                names.push(decode(bytes.subarray(at,end)));
                if (sync || op === 27) names.push(dir);
                at = end + 1;
            }
            return names;
        }
        default: return ;
        }
    }
    return function(active) {
        if (arguments.length > 1) return finish(...arguments);
        if (active !== undefined) {
            if (reading) {
                const data=io(-19);
                if (data) {
                    process._stdinData(new Uint8Array(data));
                    return 0;
                }
            }
            return dispatch(active);
        }
        if (!pending) return false;
        pending = false;
        drain();
        return true;
    };
})
