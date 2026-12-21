// One turn handles one endpoint, then returns to the Promise checkpoint.
const endpoints = new Set();
const empty = new Uint8Array();
let io;
globalThis.__nodeNetwork(binding => {
    io = binding;
    return () => {
        for (const e of endpoints) {
            if (!e._step()) continue;
            if (endpoints.delete(e)) endpoints.add(e);
            return true;
        }
        return false;
    };
});
delete globalThis.__nodeNetwork;

export const encode = text => io("encode", text);
export const decode = bytes => io("decode", bytes);
export class Events {
    _events = new Map();
    on(name, fn) {
        if (typeof fn !== "function") throw new TypeError("Expected a listener");
        const handlers = this._events.get(name) || [];
        handlers.push(fn);
        this._events.set(name, handlers);
        return this;
    }
    off(name, fn) {
        const list = this._events.get(name);
        if (list) this._events.set(name, list.filter(f => f !== fn));
        return this;
    }
    once(name, fn) {
        const once = (...args) => { this.off(name, once); fn.apply(this, args); };
        return this.on(name, once);
    }
    emit(name, ...args) {
        const listeners = this._events.get(name);
        if (!listeners?.length && name === "error") throw args[0];
        for (const fn of listeners?.slice() || []) fn.apply(this, args);
        return !!listeners?.length;
    }
}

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

export function lookupIPv4(host) {
    return new Promise((resolve, reject) => {
        if (typeof host !== "string") throw new TypeError("Expected hostname");
        const id = io("lookup", 0, host);
        if (typeof id === "string") return resolve({address:id, family:4});
        if (id < 0) return reject(error(id));
        endpoints.add({
            _step() {
                const result = io("resolved", id);
                if (!result) return false;
                endpoints.delete(this);
                if (typeof result === "string") resolve({address:result, family:4});
                else reject(error(result));
                return true;
            }
        });
    });
}

class Endpoint extends Events {
    _id = 0;
    _finish(rc, abort = false) {
        if (!endpoints.delete(this)) return;
        if (this._id > 0) io(abort || rc ? "abort" : "close", this._id);
        this._id = 0;
        if (rc) this.emit("error", error(rc));
        this.emit("close", !!rc);
    }
}

export class Server extends Endpoint {
    listen(port, host, callback) {
        if (this._id) throw new Error("Already listening");
        [port, host, callback] = options(port, host, callback, "127.0.0.1");
        if (host === "localhost") host = "127.0.0.1";
        if (callback) this.once("listening", callback);
        this._host = host;
        this._id = io("listen", port, host);
        this.listening = false;
        endpoints.add(this);
        return this;
    }
    address() {
        return this._id > 0 ? {address:this._host, family:"IPv4", port:io("port", this._id)} : null;
    }
    close(callback) {
        if (callback) this.once("close", callback);
        this.listening = false;
        this._finish(0);
        return this;
    }
    _step() {
        if (this._id < 0) this._finish(this._id);
        else if (!this.listening) {
            this.listening = true;
            this.emit("listening");
        } else {
            const id = io("accept", this._id);
            if (!id) return false;
            if (id < 0) this._finish(id);
            else {
                const client = new Socket();
                client._id = id;
                endpoints.add(client);
                this.emit("connection", client);
            }
        }
        return true;
    }
}

export class Socket extends Endpoint {
    connecting = false;
    destroyed = false;
    writableLength = 0;
    _writes = [];
    _ending = false;
    _sent = false;
    _eof = false;
    _blocked = false;
    _paused = false;
    _tail = empty;
    connect(port, host, callback) {
        if (this._id || this.destroyed) throw new Error("Socket already used");
        [port, host, callback] = options(port, host, callback, "localhost");
        if (!port) throw new RangeError("Invalid port");
        if (callback) this.once("connect", callback);
        this.connecting = true;
        this._id = io("connect", port, host);
        endpoints.add(this);
        return this;
    }
    pause() { this._paused = true; return this; }
    resume() { this._paused = false; return this; }
    setEncoding(name) {
        if (!/^utf-?8$/i.test(name)) throw new Error("Only UTF-8 is supported");
        this._text = true;
        return this;
    }
    write(chunk, callback) {
        if (this.destroyed || this._ending) throw new Error("Socket not writable");
        if (typeof chunk === "string") chunk = io("encode", chunk);
        if (!(chunk instanceof Uint8Array)) throw new TypeError("Expected string or Uint8Array");
        this._writes.push({chunk, offset:0, callback});
        this.writableLength += chunk.length;
        if (this.writableLength >= 16384) this._blocked = true;
        return !this._blocked;
    }
    end(chunk, callback) {
        if (typeof chunk === "function") callback = chunk;
        else if (chunk !== undefined) this.write(chunk);
        if (callback) this.once("finish", callback);
        this._ending = true;
        return this;
    }
    destroy() { this._finish(0, true); return this; }
    _finish(rc, abort) {
        clearTimeout(this._handshakeTimer);
        this.destroyed = true;
        this.connecting = false;
        this._writes.length = this.writableLength = 0;
        super._finish(rc, abort);
    }
    _data(bytes) {
        if (!this._text) {
            Object.defineProperty(bytes, "toString", {value() { return io("decode", this); }});
            this.emit("data", bytes);
            return;
        }
        // Preserve an incomplete UTF-8 sequence across arbitrary TCP segments.
        if (this._tail.length) {
            const joined = new Uint8Array(this._tail.length + bytes.length);
            joined.set(this._tail);
            joined.set(bytes, this._tail.length);
            bytes = joined;
        }
        let end = bytes.length, i = end - 1;
        while (i > 0 && end - i < 4 && (bytes[i] & 192) === 128) i--;
        const lead = bytes[i];
        const need = lead >= 240 ? 4 : lead >= 224 ? 3 : lead >= 192 ? 2 : 1;
        if (end - i < need) end = i;
        this._tail = end === bytes.length ? empty : bytes.slice(end);
        if (end) this.emit("data", io("decode", bytes.subarray(0, end)));
    }
    _step() {
        if (this._id < 0) this._finish(this._id);
        else if (this.connecting) {
            const rc = io("status", this._id);
            if (!rc) return false;
            if (rc < 0) this._finish(rc);
            else {
                this.connecting = false;
                this.emit("connect");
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
                    if (this._tail.length) this.emit("data", io("decode", this._tail));
                    this.emit("end");
                    this._ending = true;
                } else if (typeof data === "number") this._finish(data);
                else this._data(data);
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
export default {Server, Socket, createServer, connect, createConnection};
