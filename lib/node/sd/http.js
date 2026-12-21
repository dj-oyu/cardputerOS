// HTTP/1.x, one exchange per socket. Body data stays binary until setEncoding.
import net, {Events, Socket, encode, decode} from "node:net";

const token = /^[!#$%&'*+.^_\x60|~0-9A-Za-z-]+$/;
const reasons = {200:"OK", 201:"Created", 204:"No Content", 301:"Moved Permanently",
    302:"Found", 304:"Not Modified", 400:"Bad Request", 404:"Not Found", 500:"Internal Server Error"};
function invalid() { throw new Error("Invalid HTTP message"); }
function header(map, name, value, incoming = false) {
    if (!token.test(name) || /[^\t\x20-\x7e]/.test(value)) invalid();
    const key = name.toLowerCase();
    if (incoming && key in map) {
        if (["host","content-length","transfer-encoding"].includes(key)) invalid();
        value = map[key] + ", " + value;
    }
    map[key] = String(value);
}
function framing(h) {
    if ("transfer-encoding" in h) {
        if ("content-length" in h || h["transfer-encoding"].toLowerCase() !== "chunked") invalid();
        return "chunked";
    }
    if (!("content-length" in h)) return null;
    const value = h["content-length"];
    if (!/^[0-9]+$/.test(value) || !Number.isSafeInteger(+value)) invalid();
    return +value;
}
export class IncomingMessage extends Events {
    constructor(socket) {
        super();
        this.socket = socket;
        this.headers = Object.create(null);
        this._tail = new Uint8Array();
        this.complete = false;
    }
    setEncoding(name) { return Socket.prototype.setEncoding.call(this, name); }
    pause() { this.socket.pause(); return this; }
    resume() { this.socket.resume(); return this; }
}

function receive(socket, method, onHeaders, fail) {
    const msg = new IncomingMessage(socket);
    let state = "start", line = "", budget = 16384, left = 0;
    function finish() {
        state = "done";
        msg.complete = true;
        if (msg._tail.length) msg.emit("data", decode(msg._tail));
        msg.emit("end");
        if (method && !socket.destroyed) socket.end();
    }
    function consume(text) {
        if (state === "start") {
            const match = method ? /^HTTP\/1\.([01]) (\d{3})(?: (.*))?$/.exec(text)
                                 : /^(\S+) ([^\x00-\x20\x7f]+) HTTP\/1\.([01])$/.exec(text);
            if (!match) invalid();
            if (method) {
                msg.statusCode = +match[2];
                msg.statusMessage = match[3] || "";
                msg.httpVersion = "1." + match[1];
            } else {
                if (!token.test(match[1])) invalid();
                msg.method = match[1];
                msg.url = match[2];
                msg.httpVersion = "1." + match[3];
            }
            state = "headers";
        } else if (state === "headers") {
            if (text) {
                const i = text.indexOf(":");
                if (i <= 0) invalid();
                header(msg.headers, text.slice(0,i), text.slice(i+1).trim(), true);
                return;
            }
            if (!method && msg.httpVersion === "1.1" && !msg.headers.host) invalid();
            const size = framing(msg.headers);
            if (method && msg.statusCode < 200) {
                if (msg.statusCode === 101) invalid();
                msg.headers = Object.create(null);
                state = "start";
                return;
            }
            onHeaders(msg);
            if (method === "HEAD" || [204,304].includes(msg.statusCode) || size === 0 ||
                (!method && size === null)) finish();
            else if (size === "chunked") state = "size";
            else { left = size ?? Infinity; state = "body"; }
        } else if (state === "size") {
            if (!/^[0-9a-fA-F]+(?:;[ -~]*)?$/.test(text)) invalid();
            left = parseInt(text,16);
            if (!Number.isSafeInteger(left)) invalid();
            state = left ? "chunk" : "trailers";
            budget = 16384;
        } else if (state === "separator") {
            if (text) invalid();
            state = "size";
        } else if (state === "trailers") {
            if (!text) finish();
            else if (!text.includes(":")) invalid();
        }
    }
    socket.on("data", bytes => {
        if (state === "done") return;
        try {
            let at = 0;
            while (at < bytes.length && state !== "done") {
                if (state === "body" || state === "chunk") {
                    const n = Math.min(left, bytes.length - at);
                    Socket.prototype._data.call(msg, bytes.subarray(at, at+n));
                    at += n;
                    left -= n;
                    if (!left) {
                        if (state === "body") finish();
                        else state = "separator";
                    }
                } else {
                    if (--budget < 0) invalid();
                    const byte = bytes[at++];
                    if (byte !== 10) line += String.fromCharCode(byte);
                    else {
                        if (!line.endsWith("\r") || /[\r\n]/.test(line.slice(0,-1))) invalid();
                        consume(line.slice(0,-1));
                        line = "";
                    }
                }
            }
        } catch (e) { state = "done"; fail(e); }
    });
    socket.on("end", () => {
        if (state === "body" && left === Infinity) finish();
        else if (state !== "done") fail(new Error("Incomplete HTTP message"));
    });
}

class Outgoing extends Events {
    constructor(socket, method, path, headers) {
        super();
        this.socket = socket;
        this.method = method;
        this.path = path;
        this.statusCode = 200;
        this.headersSent = this.writableEnded = false;
        this.headers = Object.create(null);
        for (const [key, value] of Object.entries(headers || {})) this.setHeader(key, value);
        socket.on("drain", () => this.emit("drain"));
    }
    setHeader(k, v) {
        if (this.headersSent) throw new Error("Headers already sent");
        header(this.headers, k, String(v));
        return this;
    }
    getHeader(k) { return this.headers[k.toLowerCase()]; }
    _start(length) {
        if (this.headersSent) return;
        const h = this.headers;
        h.connection = "close";
        this.noBody = !this.path && (this.method === "HEAD" || [204,304].includes(this.statusCode));
        if (!this.noBody && framing(h) === null) {
            if (length === undefined) h["transfer-encoding"] = "chunked";
            else h["content-length"] = String(length);
        }
        this.remaining = framing(h);
        const start = this.path ? this.method + " " + this.path + " HTTP/1.1"
            : "HTTP/1.1 " + this.statusCode + " " + (reasons[this.statusCode] || "Response");
        if (/[\r\n]/.test(start)) invalid();
        const fields = Object.keys(h).map(k => k + ": " + h[k] + "\r\n").join("");
        if (start.length + fields.length + 4 > 16384) invalid();
        this.headersSent = true;
        this.socket.write(start + "\r\n" + fields + "\r\n");
    }
    write(chunk) {
        if (this.writableEnded) throw new Error("write after end");
        const b = typeof chunk === "string" ? encode(chunk) : chunk;
        if (!(b instanceof Uint8Array)) throw new TypeError("Expected string or Uint8Array");
        this._start();
        if (!b.length || this.noBody) return true;
        if (this.remaining === "chunked") {
            this.socket.write(b.length.toString(16) + "\r\n");
            this.socket.write(b);
            return this.socket.write("\r\n");
        }
        if (b.length > this.remaining) invalid();
        this.remaining -= b.length;
        return this.socket.write(b);
    }
    end(chunk) {
        if (this.writableEnded) return this;
        const b = typeof chunk === "string" ? encode(chunk) : chunk;
        this._start(b?.length ?? 0);
        if (b !== undefined) this.write(b);
        if (!this.noBody && this.remaining === "chunked") this.socket.write("0\r\n\r\n");
        else if (!this.noBody && this.remaining) invalid();
        this.writableEnded = true;
        if (!this.path) this.socket.end();
        this.emit("finish");
        return this;
    }
    destroy() { this.socket.destroy(); }
}
export class ServerResponse extends Outgoing {
    writeHead(status, headers = {}) {
        if (!Number.isInteger(status) || status < 200 || status > 599) invalid();
        this.statusCode = status;
        for (const [k,v] of Object.entries(headers)) this.setHeader(k,v);
        this._start();
        return this;
    }
}

export function serve(transport, options, handler) {
    const server = transport === net ? net.createServer() : transport.createServer(options);
    if (handler) server.on("request", handler);
    server.on(transport === net ? "connection" : "secureConnection", socket => {
        const fail = err => { socket.destroy(); server.emit("clientError", err, socket); };
        socket.on("error", fail);
        receive(socket, null, req => server.emit("request", req, new ServerResponse(socket, req.method)), fail);
    });
    return server;
}

export function send(transport, target, options, callback) {
    if (typeof options === "function") { callback = options; options = {}; }
    const secure = transport !== net;
    if (typeof target === "string") {
        const m = /^(https?):\/\/([^:/?#@\s]+)(?::([0-9]+))?([^#]*)/.exec(target);
        if (!m || m[1] !== (secure ? "https" : "http") || (m[4] && !/^[/?]/.test(m[4]))) invalid();
        target = {hostname:m[2], port:m[3], path:m[4].startsWith("/") ? m[4] : "/" + m[4]};
    }
    const opt = {...target, ...options};
    const host = opt.hostname ?? opt.host ?? "localhost";
    const port = Number(opt.port ?? (secure ? 443 : 80));
    const path = opt.path ?? "/";
    const method = (opt.method ?? "GET").toUpperCase();
    if (!token.test(method) || !/^\/[!-~]*$/.test(path) || /[\s\r\n]/.test(host)) invalid();
    const socket = transport.connect({...opt, host, port});
    try {
        const req = new Outgoing(socket, method, path, opt.headers);
        if (!req.getHeader("host")) req.setHeader("host", host + (port === (secure ? 443 : 80) ? "" : ":" + port));
        if (callback) req.once("response", callback);
        socket.on("error", e => req.emit("error", e));
        socket.on("close", () => req.emit("close"));
        receive(socket, method, msg => req.emit("response", msg), e => { socket.destroy(); req.emit("error", e); });
        return req;
    } catch (e) { socket.destroy(); throw e; }
}

export const createServer = (options, handler) => serve(net, {}, typeof options === "function" ? options : handler);
export const request = (...args) => send(net, ...args);
export const get = (...args) => request(...args).end();
export default {createServer, request, get};
