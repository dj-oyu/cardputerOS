// One turn handles one endpoint, then returns to the Promise checkpoint.
const endpoints = new Set();
const slots = [];
let work;
function register(e) {
    endpoints.add(e);
    if (e._id > 0) slots[e._id - 1] = e;
    work.add(e);
}
function unregister(e) {
    if (!endpoints.delete(e)) return false;
    work.delete(e);
    if (e._id > 0) slots[e._id - 1] = undefined;
    return true;
}
import {StringDecoder} from "node:string_decoder";
import {AbortError,getTimerDuration,validateFunction,validateAbortSignal} from "./validators.js";
import {isIP,isIPv4,isIPv6} from "./ip.js";
export {isIP,isIPv4,isIPv6};
let io,frame,contexts;
function capture(endpoint) {
    const current=frame();
    if (current) (contexts ??= new WeakMap()).set(endpoint,current);
    else contexts?.delete(endpoint);
}
globalThis.__nodeNetwork((binding,exchange) => {
    io = binding;
    frame = exchange;
    // Older kernels reject tcpReady with -EINVAL. Keep their scan path.
    work = io("tcpReady",0) < 0 ? endpoints : new Set();
    return () => {
        if (!endpoints.size) return false;
        if (work !== endpoints) {
            let mask = io("tcpReady",0);
            while (mask) {
                const e = slots[31 - Math.clz32(mask & -mask)];
                if (e) work.add(e);
                mask &= mask - 1;
            }
        }
        for (const e of work) {
            const prior=frame(contexts?.get(e));
            let progress;
            try { progress=e._step(); }
            finally { frame(prior); }
            if (!progress) {
                // UDP and standalone DNS still use the shared semaphore.
                if (work !== endpoints && e._id > 0) work.delete(e);
                continue;
            }
            // Drain buffered reads/TLS, partial writes and accepts fairly.
            if (work.delete(e)) work.add(e);
            return true;
        }
        return false;
    };
});
delete globalThis.__nodeNetwork;

export const encode = text => io("encode", text);
// Restore the requesting task when an Agent dispatches from a different socket.
export function bindRequest(fn) {
    const context=frame();
    return socket => {
        const prior=frame(context);
        try { fn(socket); } finally { frame(prior); }
    };
}
export const httpScan = (bytes, at, chunks) => io("httpScan", bytes, at, chunks);
import {EventEmitter as Events,addAbortListener} from "node:events";
export {Events};

function options(port, host, callback, fallback) {
    if (typeof host === "function") callback = host;
    if (port && typeof port === "object") ({port, host} = port);
    port = Number(port);
    if (!Number.isInteger(port) || port < 0 || port > 65535) throw new RangeError("Invalid port");
    return [port, typeof host === "string" ? host : fallback, callback];
}

function error(rc) {
    const code = ({2:"ENOTFOUND", 12:"ENOMEM", 16:"EBUSY", 22:"EINVAL",
                   104:"ECONNRESET", 110:"ETIMEDOUT", 111:"ECONNREFUSED", 113:"EHOSTUNREACH",
                   301:"ERR_TLS_SETUP", 302:"CERT_UNTRUSTED", 303:"CERT_REVOKED",
                   304:"CERT_DATE_INVALID", 305:"ERR_TLS_CERT_ALTNAME_INVALID",
                   306:"ERR_TLS_PROTOCOL", 307:"ERR_TLS_TRUST_STORE"})[-rc] || "EIO";
    return Object.assign(new Error(code + " (" + rc + ")"), {code, errno:rc});
}

export function dnsServers() {
    const servers = [];
    for (let index=0;;index++) {
        const ip = io("dnsServer",index);
        if (ip === undefined) return servers;
        if (ip !== null) servers.push(ip);
    }
}

export function lookupIPv4(host) {
    return new Promise((resolve, reject) => {
        if (typeof host !== "string") throw new TypeError("Expected hostname");
        const id = io("lookup", 0, host);
        if (typeof id === "string") return resolve({address:id, family:4});
        if (id < 0) return reject(error(id));
        register({
            _step() {
                const result = io("resolved", id);
                if (!result) return false;
                unregister(this);
                if (typeof result === "string") resolve({address:result, family:4});
                else reject(error(result));
                return true;
            }
        });
    });
}

// Keep native handles private and use the same round-robin dispatch as TCP.
export function openDatagram(host, port, receiver, reuse = false) {
    const id = io("udpBind",port,host,reuse);
    if (id < 0) {
        const err = error(id);
        if (id === -16) err.code = "EADDRINUSE";
        throw err;
    }
    const endpoint = {
        port: io("port",id),
        option(name,value,iface) {
            if (!endpoints.has(this)) throw error(-22);
            const rc = iface === undefined ? io("udp"+name,id,value) : io("udp"+name,id,value,iface);
            if (rc < 0) {
                const err = error(rc);
                err.code = ({2:"EADDRNOTAVAIL",16:"EADDRINUSE",19:"ENODEV"})[-rc] ?? err.code;
                throw err;
            }
        },
        _step() {
            const packet = io("udpRead",id);
            if (packet === null) return false;
            if (typeof packet === "number") receiver.emit("error",error(packet));
            else {
                const [bytes,address,port] = packet;
                const buf = Object.setPrototypeOf(bytes,Buffer.prototype);
                receiver.emit("message",buf,{address,port,family:"IPv4",size:buf.length});
            }
            return true;
        },
        peer(address,port) {
            if (!endpoints.has(this)) throw error(-22);
            const rc = io("udpPeer",id,address,port);
            if (rc < 0) throw error(rc);
        },
        send(address,port,bytes) {
            if (!endpoints.has(this)) throw error(-22);
            const rc = io("udpSend",id,address,port,bytes);
            if (rc < 0) throw error(rc);
            return rc;
        },
        ref() { if (endpoints.has(this)) io("ref",id); },
        unref() { if (endpoints.has(this)) io("unref",id); },
        close() {
            contexts?.delete(this);
            if (unregister(this)) io("close",id);
        }
    };
    capture(endpoint);
    register(endpoint);
    return endpoint;
}

class Endpoint extends Events {
    // Node net's addServerAbortSignalOption and stream cancellation share
    // a lifetime here. A queued abort must not close a later listen().
    #subscriptions;
    #pendingAbort = false;
    _watch(signal) {
        if (signal === undefined) return this.#pendingAbort;
        validateAbortSignal(signal,"options.signal");
        const aborted = signal.aborted;
        const subscription = addAbortListener(signal,()=>{
            if (!this.#subscriptions?.includes(subscription)) return;
            if (this instanceof Server) this.close();
            else this.destroy(new AbortError(undefined,{cause:signal.reason}));
        });
        // The constructor and connect() may each supply a signal.
        (this.#subscriptions ??= []).push(subscription);
        this.#pendingAbort ||= aborted;
        return this.#pendingAbort;
    }
    _unwatch() {
        if (this.#subscriptions)
            for (const item of this.#subscriptions) item[Symbol.dispose]();
        this.#subscriptions = undefined;
        this.#pendingAbort = false;
    }
    _id = 0;
    _drop(abort) {
        if (!unregister(this)) return false;
        contexts?.delete(this);
        if (this._id > 0) io(abort ? "abort" : "close", this._id);
        this._id = 0;
        return true;
    }
    _finish(rc, abort = false) {
        this._unwatch();
        if (!this._drop(abort || rc) && !abort) return;
        if (abort && rc) {
            // A user-supplied destroy(error) closes the handle now, but
            // delivers the original error before close on the next tick.
            process.nextTick(()=>{
                this.emit("error",rc);
                this.emit("close",true);
            });
            return;
        }
        if (rc) this.emit("error", error(rc));
        this.emit("close", !!rc);
    }
}

export class Server extends Endpoint {
    _unref = false;
    listening = false;
    #connections = 0;
    #closing = false;
    #onListening;
    _unwatch() {
        super._unwatch();
        if (this.#onListening) this.off("listening",this.#onListening);
        this.#onListening = undefined;
    }
    // Adapted from Node.js net.Server.getConnections and _emitCloseIfDrained.
    getConnections(callback) {
        validateFunction(callback,"callback");
        process.nextTick(callback,null,this.#connections);
        return this;
    }
    #drained() {
        if (this.#closing && !this.#connections) {
            this.#closing = false;
            process.nextTick(()=>this.emit("close"));
        }
    }
    _releasePeer() {
        this.#connections--;
        this.#drained();
    }
    ref() {
        this._unref = false;
        if (this._id > 0) io("ref",this._id);
        return this;
    }
    unref() {
        this._unref = true;
        if (this._id > 0) io("unref",this._id);
        return this;
    }
    listen(port, host, callback) {
        if (endpoints.has(this) || this.#closing) throw new Error("Already listening or closing");
        const signal = port?.signal;
        [port, host, callback] = options(port, host, callback, "127.0.0.1");
        if (host === "localhost") host = "127.0.0.1";
        const cancelled = this._watch(signal);
        if (!cancelled && callback) {
            this.once("listening",callback);
            this.#onListening = callback;
        }
        this._id = cancelled ? 0 : io("listen", port, host);
        if (this._unref && this._id > 0) io("unref",this._id);
        this.listening = false;
        capture(this);
        register(this);
        return this;
    }
    address() {
        return this._id > 0 ? {...io("local",this._id),family:"IPv4"} : null;
    }
    close(callback) {
        if (callback) {
            if (endpoints.has(this)) this.once("close",callback);
            else process.nextTick(callback,Object.assign(Error("Server is not running"),{code:"ERR_SERVER_NOT_RUNNING"}));
        }
        if (!this._drop(false)) return this;
        this._unwatch();
        this.listening = false;
        this.#closing = true;
        this.#drained();
        return this;
    }
    _step() {
        if (this._id < 0) this._finish(this._id);
        else if (!this.listening) {
            this.listening = true;
            this.#onListening = undefined;
            this.emit("listening");
        } else {
            const id = io("accept", this._id);
            if (!id) return false;
            if (id < 0) this._finish(id);
            else if (this.maxConnections != null && this.#connections >= this.maxConnections) {
                let info;
                try {
                    if (this.listenerCount("drop")) {
                        const local = io("local",id), remote = io("peer",id);
                        info = {localAddress:local.address,localPort:local.port,localFamily:"IPv4",
                                remoteAddress:remote.address,remotePort:remote.port,remoteFamily:"IPv4"};
                    }
                } finally { io("close",id); }
                if (info) this.emit("drop",info);
            } else {
                const client = new Socket();
                client._id = id;
                client._server = this;
                this.#connections++;
                capture(client);
                register(client);
                this.emit("connection", client);
            }
        }
        return true;
    }
}

function onStreamTimeout(socket) {
    socket.emit("timeout");
}

export class Socket extends Endpoint {
    constructor(options) {
        super();
        this._watch(options?.signal);
    }
    #local;
    #peer;
    #read = 0;
    #written = 0;
    get bytesRead() { return this.#read; }
    get readable() { return !this.destroyed && !this._eof; }
    get writable() { return !this.destroyed && !this._ending; }
    get readableEnded() { return this._eof; }
    get writableEnded() { return this._ending; }
    get writableFinished() { return this._sent; }
    get readableDidRead() { return this.#read!==0; }
    get readableAborted() { return this.destroyed && !this._eof; }
    get [Symbol.for("nodejs.stream.readable")]() { return this.readable; }
    errored=null;
    get bytesWritten() { return this.#written; }
    get readyState() {
        if (this.connecting) return "opening";
        if (this.destroyed || (this._eof && this._ending)) return "closed";
        return this._ending ? "readOnly" : this._eof ? "writeOnly" : "open";
    }
    #sockname() {
        if (this._id > 0 && !this.connecting) return this.#local ??= io("local",this._id);
    }
    #peername() {
        if (this._id > 0 && !this.connecting) this.#peer ??= io("peer",this._id);
        return this.#peer;
    }
    address() {
        const local = this.#sockname();
        return local ? {...local,family:"IPv4"} : {};
    }
    get localAddress() { return this.#sockname()?.address; }
    get localPort() { return this.#sockname()?.port; }
    get localFamily() { return this.#sockname() && "IPv4"; }
    get remoteAddress() { return this.#peername()?.address; }
    get remotePort() { return this.#peername()?.port; }
    get remoteFamily() { return this.#peername() && "IPv4"; }
    ref() {
        if (!this._id) this.once("connect",this.ref);
        else if (this._id > 0) io("ref",this._id);
        return this;
    }
    unref() {
        if (!this._id) this.once("connect",this.unref);
        else if (this._id > 0) io("unref",this._id);
        return this;
    }
    #timer;
    #duration = 0;
    // Adapted from Node.js internal/stream_base_commons.setStreamTimeout.
    // After a notification the next I/O progress arms a fresh deadline.
    setTimeout(msecs, callback) {
        if (this.destroyed) return this;
        const duration = getTimerDuration(msecs);
        if (callback !== undefined) validateFunction(callback,"callback");
        this.timeout = msecs;
        if (duration !== this.#duration) {
            clearTimeout(this.#timer);
            this.#timer = undefined;
        }
        this.#duration = duration;
        if (!duration) {
            if (callback) this.off("timeout",callback);
        } else {
            this.#touch();
            if (callback) this.once("timeout",callback);
        }
        return this;
    }
    #touch() {
        if (this.#timer) this.#timer.refresh();
        else if (this.#duration)
            this.#timer = setTimeout(onStreamTimeout,this.#duration,this).unref();
    }
    connecting = false;
    destroyed = false;
    writableLength = 0;
    _writes = [];
    _ending = false;
    _sent = false;
    _eof = false;
    _blocked = false;
    _paused = false;
    connect(port, host, callback) {
        if (this._id || this.connecting || this.destroyed) throw new Error("Socket already used");
        const {timeout,signal} = port ?? {};
        [port, host, callback] = options(port, host, callback, "localhost");
        if (!port) throw new RangeError("Invalid port");
        if (timeout !== undefined) this.setTimeout(timeout);
        if (this._watch(signal)) {
            this.connecting = true;
            return this;
        }
        if (callback) this.once("connect", callback);
        this.connecting = true;
        this.#local = this.#peer = undefined;
        this._id = io("connect", port, host);
        capture(this);
        register(this);
        return this;
    }
    pause() { this._paused = true; return this; }
    _pool(idle) {
        const ok = !this.destroyed && !this.connecting && !this._eof && !this._ending &&
            !this._decoder && !this._writes.length && io(idle ? "pool" : "reuse",this._id) === 1;
        if (ok) {
            if (idle) { contexts?.delete(this); this.unref(); }
            else { capture(this); this.ref(); }
        }
        return ok;
    }
    resume() {
        if (this._paused && this._id > 0) work.add(this);
        this._paused = false;
        return this;
    }
    get readableEncoding() { return this._decoder?.encoding ?? null; }
    setEncoding(name) {
        this._decoder = new StringDecoder(name);
        return this;
    }
    write(chunk, callback) {
        if (this.destroyed || this._ending) throw new Error("Socket not writable");
        if (typeof chunk === "string") chunk = io("encode", chunk);
        if (!(chunk instanceof Uint8Array)) throw new TypeError("Expected string or Uint8Array");
        if (!this._writes.length && this._id > 0) work.add(this);
        this._writes.push({chunk, offset:0, callback});
        this.writableLength += chunk.length;
        this.#written += chunk.length;
        if (this.writableLength >= 16384) this._blocked = true;
        return !this._blocked;
    }
    end(chunk, callback) {
        if (typeof chunk === "function") callback = chunk;
        else if (chunk !== undefined) this.write(chunk);
        if (callback) this.once("finish", callback);
        this._ending = true;
        if (this._id > 0) work.add(this);
        return this;
    }
    destroy(err) { this._finish(err || 0, true); return this; }
    _finish(rc, abort) {
        if (this.destroyed) return;
        clearTimeout(this.#timer);
        clearTimeout(this._handshakeTimer);
        this._checkout = null;
        this.destroyed = true;
        if (rc) this.errored=abort ? rc : error(rc);
        this.connecting = false;
        this._writes.length = this.writableLength = 0;
        const server = this._server;
        this._server = undefined;
        // A normal close emits synchronously. An abort with an error queues
        // error and close first, so queue the server's drained event last.
        if (!(abort && rc)) server?._releasePeer();
        super._finish(rc, abort);
        if (abort && rc) server?._releasePeer();
    }
    _data(bytes) {
        if (!this._decoder) {
            Object.setPrototypeOf(bytes, Buffer.prototype);
            this.emit("data", bytes);
            return;
        }
        const value = this._decoder.write(bytes);
        if (value) this.emit("data",value);
    }
    _step() {
        if (this._id < 0) this._finish(this._id);
        else if (this.connecting) {
            const rc = io("status", this._id);
            if (!rc) return false;
            if (rc < 0) this._finish(rc);
            else {
                this.connecting = false;
                this.#touch();
                this.emit("connect");
            }
        } else if (this._checkout) {
            const rc = io("checked", this._id);
            if (!rc) return false;
            const reconnect = this._checkout;
            this._checkout = null;
            if (rc < 0) {
                unregister(this);
                io("abort",this._id);
                this._id = 0;
                reconnect();
            }
        } else if (this._tls) {
            const {server, name, pem} = this._tls;
            if (!this._tls.started) {
                this._tls.started = true;
                const rc = io(server ? "tlsServer" : "tlsClient", this._id, name, pem);
                if (rc < 0) this._finish(rc);
                return true;
            }
            const rc = io("handshake", this._id);
            if (!rc) return false;
            if (rc < 0) this._finish(rc);
            else if (rc === 1) {
                clearTimeout(this._handshakeTimer);
                this._tls = null;
                this.authorized = !server;
                this.#touch();
                this.emit(server ? "secure" : "secureConnect");
            }
        } else {
            if (this._blocked && !this.writableLength) {
                this._blocked = false;
                this.emit("drain");
                return true;
            }
            const w = this._writes[0];
            if (w) {
                const n = w.chunk.length ? io("write", this._id, w.chunk, w.offset) : 0;
                if (n < 0) { this._finish(n); return true; }
                this.writableLength -= n;
                if (n) this.#touch();
                w.offset += n;
                if (w.offset === w.chunk.length) {
                    this._writes.shift();
                    if (w.callback) w.callback();
                    return true;
                }
                if (n) return true;
            } else if (this._ending && !this._sent) {
                const rc = io("end", this._id);
                if (rc === -11) return false;
                if (rc < 0) this._finish(rc);
                else { this._sent = true; this.emit("finish"); }
                return true;
            }
            if (this._eof && this._sent) this._finish(0);
            else if (!this._eof && !this._paused) {
                const data = io("read", this._id);
                if (data === 0) return false;
                if (data === null) {
                    this._eof = true;
                    const last = this._decoder?.end();
                    if (last) this.emit("data",last);
                    this.emit("end");
                    this._ending = true;
                } else if (typeof data === "number") this._finish(data);
                else {
                    this.#touch();
                    this.#read += data.byteLength;
                    this._data(data);
                }
            } else return false;
        }
        return true;
    }
}

export function createServer(callback) {
    const server = new Server();
    return callback ? server.on("connection", callback) : server;
}
export function connect(...args) { return new Socket().connect(...args); }
export const createConnection = connect;
export default {Server, Socket, createServer, connect, createConnection,isIP,isIPv4,isIPv6};
