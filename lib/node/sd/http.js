// HTTP/1.x, one active exchange per socket. Body data stays binary until setEncoding.
import net, {Events, Socket, encode, httpScan, bindRequest} from "node:net";
import {Agent} from "./http-agent.js";
import {active} from "./diagnostics-state.js";
import {HeaderMessage,token,incoming,incomingField,distinct,validateHeaderName,validateHeaderValue} from "./http-headers.js";
export {validateHeaderName,validateHeaderValue};
import {installServer} from "./http-server.js";
import {addAbortListener} from "node:events";
import {AbortError,getTimerDuration,validateAbortSignal} from "./validators.js";
export {Agent};
export const globalAgent = new Agent({keepAlive:true,timeout:5000});
const closes = value => /(?:^|,)\s*close\s*(?:,|$)/i.test(value);

const reasons = {200:"OK", 201:"Created", 204:"No Content", 301:"Moved Permanently",
    302:"Found", 304:"Not Modified", 400:"Bad Request", 404:"Not Found", 500:"Internal Server Error"};
function invalid() { throw new Error("Invalid HTTP message"); }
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
        this.rawHeaders = [];
        this.trailers = Object.create(null);
        this.rawTrailers = [];
        this.complete = false;
        this.aborted = false;
        this.destroyed = false;
    }
    get headersDistinct() { return this._distinct ??= distinct(this.rawHeaders); }
    get trailersDistinct() { return this._trailerValues ??= distinct(this.rawTrailers); }
    get readableEncoding() { return this._decoder?.encoding ?? null; }
    setEncoding(name) { return Socket.prototype.setEncoding.call(this, name); }
    setTimeout(msecs, callback) {
        if (!this.complete) {
            if (callback) this.on("timeout",callback);
            this.socket.setTimeout(msecs);
        }
        return this;
    }
    pause() { if (!this.complete) this.socket.pause(); return this; }
    resume() { if (!this.complete) this.socket.resume(); return this; }
}

function receive(socket, method, onHeaders, fail, upgrade, release, reader) {
    const msg = new IncomingMessage(socket);
    let state = "start", budget = 16384, left = 0;
    const parts = [];
    function finish() {
        state = "done";
        msg.complete = true;
        const last = msg._decoder?.end();
        if (last) msg.emit("data",last);
        msg.emit("end");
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
                incoming(msg,text);
                return;
            }
            if (!method && msg.httpVersion === "1.1" && !msg.headers.host) invalid();
            const size = framing(msg.headers);
            if (upgrade && (method ? msg.statusCode === 101 : msg.headers.upgrade &&
                /(?:^|,)\s*upgrade\s*(?:,|$)/i.test(msg.headers.connection))) {
                state = "upgrade";
                return;
            }
            if (method && msg.statusCode < 200) {
                if (msg.statusCode === 101) invalid();
                msg.headers = Object.create(null);
                msg.rawHeaders.length = 0;
                state = "start";
                return;
            }
            onHeaders(msg);
            if (socket.destroyed) return;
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
            else {
                incoming(msg,text,true);
                msg._trailerValues = undefined;
            }
        }
    }
    function data(bytes) {
        if (state === "done") return;
        try {
            let at = 0;
            while (at < bytes.length && state !== "done" && !socket.destroyed) {
                if (state === "body" || state === "chunk") {
                    const n = Math.min(left, bytes.length - at);
                    Socket.prototype._data.call(msg, bytes.subarray(at, at+n));
                    if (socket.destroyed) return;
                    at += n;
                    left -= n;
                    if (!left) {
                        if (state === "body") finish();
                        else state = "separator";
                    }
                } else {
                    // null requests a complete head if available. Older kernels
                    // interpret it as false and return the usual single line.
                    const part = httpScan(bytes, at, state === "start" && !parts.length ? null :
                        state === "size" && !parts.length && budget >= 4096);
                    if (Array.isArray(part)) {
                        if ((budget -= part[0]) < 0) invalid();
                        at += part[0];
                        consume(part[1]);
                        for (let i=2;i<part.length;i+=2) incomingField(msg,part[i],part[i+1]);
                        consume("");
                    } else {
                        if (typeof part !== "string") {
                            at += part.consumed;
                            delete part.consumed;
                            budget = 16382;
                            Socket.prototype._data.call(msg, part);
                            continue;
                        }
                        at += part.length;
                        budget -= part.length;
                        if (budget < 0) invalid();
                        if (!part.endsWith("\n")) { parts.push(part); continue; }
                        const line = parts.length ? parts.join("") + part : part;
                        parts.length = 0;
                        if (!line.endsWith("\r\n") || line.indexOf("\r") !== line.length-2) invalid();
                        consume(line.slice(0,-2));
                    }
                    if (state === "upgrade") {
                        state = "done";
                        detach();
                        msg.complete = true;
                        upgrade(msg, socket, bytes.subarray(at));
                        return;
                    }
                }
            }
            if (state === "done" && !socket.destroyed) {
                detach();
                if (!method) release(msg,bytes.subarray(at));
                else if (at !== bytes.length) socket.destroy();
                else if (!release(msg)) socket.resume().end();
            }
        } catch (e) { state = "done"; fail(e); }
    }
    function end() {
        if (!method && state === "start" && !parts.length) return;
        if (state === "body" && left === Infinity) finish();
        else if (state !== "done") fail(new Error("Incomplete HTTP message"));
    }
    function detach() {
        if (reader) reader.data = reader.end = undefined;
        else socket.off("data",data).off("end",end);
    }
    if (reader) { reader.data = data; reader.end = end; }
    else socket.on("data",data).on("end",end);
    return data;
}

class Outgoing extends HeaderMessage {
    constructor(socket, method, path, headers) {
        super();
        this.socket = socket;
        this.method = method;
        this.path = path;
        this.statusCode = 200;
        this.headersSent = this.writableEnded = false;
        this._setPairs(headers);
        this._drain = () => this.emit("drain");
        socket?.on("drain", this._drain);
    }
    _send(chunk) {
        if (this.socket) return this.socket.write(chunk);
        // Stop streaming producers until the Agent assigns a socket.
        (this._pending ??= []).push(chunk);
        return false;
    }
    // ClientRequest timeouts start on TCP connection. The same socket
    // can be reassigned immediately after a complete response.
    setTimeout(msecs, callback) {
        if (this._released || this.destroyed || this.socket?.destroyed) return this;
        this.timeout = getTimerDuration(msecs);
        if (callback) this.once("timeout",callback);
        if (!this.socket) return this;
        if (!this._onTimeout) {
            this._onTimeout = () => {
                this._onTimeout = undefined;
                this.emit("timeout");
            };
            this.socket.once("timeout",this._onTimeout);
            if (this.socket.connecting)
                this.socket.once("connect",()=>this.socket.setTimeout(this.timeout));
        }
        if (!this.socket.connecting) this.socket.setTimeout(this.timeout);
        return this;
    }
    _start(length) {
        if (this.headersSent) return;
        const h = this._wireHeaders();
        const reusable = this.path ? this.agent && (this.agent.keepAlive || this.agent.maxSockets<Infinity) : this.shouldKeepAlive;
        h.connection = this.path && h.upgrade ? "Upgrade" :
            reusable && !closes(h.connection) ? "keep-alive" : "close";
        if (!this.path && h.connection === "keep-alive" && this._keepAliveTimeout)
            h["keep-alive"] ??= "timeout=" + Math.floor(this._keepAliveTimeout/1000);
        this.noBody = !this.path && (this.method === "HEAD" || [204,304].includes(this.statusCode));
        if (!this.noBody && framing(h) === null) {
            if (length === undefined || h.trailer || this._trailers) h["transfer-encoding"] = "chunked";
            else h["content-length"] = String(length);
        }
        this.remaining = framing(h);
        if ((h.trailer || this._trailers) && this.remaining !== "chunked") invalid();
        this.statusMessage ??= reasons[this.statusCode] || "Response";
        const start = this.path ? this.method + " " + this.path + " HTTP/1.1"
            : "HTTP/1.1 " + this.statusCode + " " + this.statusMessage;
        if (/[\r\n]/.test(start)) invalid();
        const fields = this._fields(h);
        if (start.length + fields.length + 4 > 16384) invalid();
        this.headers = h;
        this.headersSent = true;
        this._send(start + "\r\n" + fields + "\r\n");
    }
    write(chunk) {
        if (this.writableEnded) throw new Error("write after end");
        const b = typeof chunk === "string" ? encode(chunk) : chunk;
        if (!(b instanceof Uint8Array)) throw new TypeError("Expected string or Uint8Array");
        this._start();
        if (!b.length || this.noBody) return true;
        if (this.remaining === "chunked") {
            this._send(b.length.toString(16) + "\r\n");
            this._send(b);
            return this._send("\r\n");
        }
        if (b.length > this.remaining) invalid();
        this.remaining -= b.length;
        return this._send(b);
    }
    end(chunk) {
        if (this.writableEnded) return this;
        const b = typeof chunk === "string" ? encode(chunk) : chunk;
        this._start(b?.length ?? 0);
        if (b !== undefined) this.write(b);
        if (!this.noBody && this.remaining === "chunked") this._send("0\r\n"+(this._trailers ?? "")+"\r\n");
        else if (!this.noBody && this.remaining) invalid();
        this.writableEnded = true;
        if (this.socket) this._finishSend();
        return this;
    }
    _finishSend() {
        if (this.path) active?.get("http.client.request.start")?.publish({request:this});
        this.emit("finish");
    }
    destroy(err) {
        if (!this._released) this.socket.destroy(err);
        return this;
    }
}
// Node.js internal/http/client and internal/streams/add-abort-signal.
// The signal belongs to this exchange, never to the pooled transport.
function emitErrorEvent(request,error) {
    active?.get("http.client.request.error")?.publish({request,error});
    request.emit("error",error);
}
class ClientRequest extends Outgoing {
    aborted = false;
    destroyed = false;
    abort() {
        if (this.aborted) return;
        this.aborted = true;
        process.nextTick(()=>this.emit("abort"));
        this.destroy();
    }
    destroy(err) {
        if (this.destroyed) return this;
        this.destroyed = true;
        if (!this.socket) {
            this._cancel?.();
            this._pending = this._cancel = this._assign = undefined;
            process.nextTick(()=>{
                if (err) emitErrorEvent(this,err);
                this.emit("close");
            });
            return this;
        }
        if (!this._released && !(this.writableEnded && this.res?.complete))
            this.socket.destroy(err);
        return this;
    }
    write(chunk) { return this.destroyed ? false : super.write(chunk); }
    end(chunk) { return this.destroyed ? this : super.end(chunk); }
}
export class ServerResponse extends Outgoing {
    setTimeout(msecs, callback) {
        if (!this._released) {
            if (callback) this.on("timeout",callback);
            this.socket.setTimeout(msecs);
        }
        return this;
    }
    writeHead(status, headers, extra) {
        if (this.headersSent) throw Object.assign(Error("Headers already sent"),{code:"ERR_HTTP_HEADERS_SENT"});
        if (!Number.isInteger(status) || status < 200 || status > 599) invalid();
        if (typeof headers === "string") {
            validateHeaderValue("statusMessage",headers);
            this.statusMessage = headers;
            headers = extra;
        }
        this.statusCode = status;
        this._setPairs(headers);
        this._start();
        return this;
    }
}

export function serve(transport, options, handler) {
    const server = transport === net ? net.createServer() : transport.createServer(options);
    if (handler) server.on("request", handler);
    installServer(server,transport !== net,options ?? {},receive,ServerResponse,closes);
    return server;
}

export function send(transport, defaultAgent, target, options, callback) {
    if (typeof options === "function") { callback = options; options = {}; }
    const secure = transport !== net;
    if (target instanceof URL) target = target.href;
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
    const agent = opt.agent ?? defaultAgent;
    if (agent !== false && (!(agent instanceof Agent) || agent.protocol !== defaultAgent.protocol))
        throw new TypeError("Unsupported HTTP agent");
    const signal = opt.signal;
    validateAbortSignal(signal,"signal");
    const connection = {...opt,host,port};
    delete connection.signal;
    const timeout = opt.timeout === undefined ? undefined : getTimerDuration(opt.timeout,"timeout");
    delete connection.timeout;
    if (secure) {
        if (agent) {
            connection.ca ??= agent.options.ca;
            connection.servername ??= agent.options.servername;
            connection.handshakeTimeout ??= agent.options.handshakeTimeout;
        }
        if (connection.rejectUnauthorized === false || agent?.options?.rejectUnauthorized === false)
            throw new Error("Certificate verification is required");
        if (typeof host !== "string" ||
            (connection.servername !== undefined && typeof connection.servername !== "string") ||
            (connection.ca !== undefined && typeof connection.ca !== "string"))
            throw new TypeError("Expected TLS hostname and PEM strings");
    }
    const abortError = () => new AbortError(undefined,{cause:signal.reason});
    if (signal?.aborted) {
        // Leave the agent untouched. No native handle is allocated.
        const req = new ClientRequest(new Socket(),method,path,opt.headers);
        req.agent = agent;
        req.reusedSocket = false;
        active?.get("http.client.request.created")?.publish({request:req});
        req.destroy();
        process.nextTick(()=>{
            emitErrorEvent(req,abortError());
            req.emit("close");
        });
        return req;
    }
    const name = agent && agent.getName(connection);
    const req = new ClientRequest(null, method, path, opt.headers);
    req.agent = agent;
    req.reusedSocket = false;
    if (!req.getHeader("host")) req.setHeader("host", host + (port === (secure ? 443 : 80) ? "" : ":" + port));
    if (callback) req.once("response", callback);
    if (timeout !== undefined) req.setTimeout(timeout);
    let subscription;
    if (agent && (!agent._available(name) || agent.requests[name])) {
        req._cancel = () => {
            subscription?.[Symbol.dispose]();
            agent._remove(name,req);
        };
        req._assign = bindRequest(handed=>{
            req._assign = req._cancel = undefined;
            try { assign(handed); } catch (e) {
                subscription?.[Symbol.dispose]();
                req.destroy(e);
            }
        });
        agent._enqueue(name,req);
    } else assign();
    if (signal) subscription = addAbortListener(signal,()=>req.destroy(abortError()));
    active?.get("http.client.request.created")?.publish({request:req});
    return req;

    function assign(handed) {
        if (handed && !handed._pool(false)) {
            handed.destroy();
            handed=null;
        }
        const pooled = handed || (agent && agent.keepAlive && agent._take(name));
        const socket = pooled || transport.connect(connection);
        try {
            req.socket = socket;
            socket.on("drain",req._drain);
            req.reusedSocket = !!pooled && !handed;
            if (req.timeout !== undefined) req.setTimeout(req.timeout);
            if (secure && pooled) socket._checkout = () => {
                req.reusedSocket = false;
                transport.reconnect(socket,connection);
            };
            let response, failure;
            const error = e => { failure = e; emitErrorEvent(req,e); };
            const detachSignal = () => {
                subscription?.[Symbol.dispose]();
                subscription = undefined;
            };
            const responseTimeout = () => response.emit("timeout");
            const detachTimeout = () => {
                if (req._onTimeout) socket.off("timeout",req._onTimeout);
                socket.off("timeout",responseTimeout);
                socket.setTimeout(0);
            };
            const close = () => {
                detachSignal();
                req.destroyed = true;
                if (socket.destroyed) detachTimeout();
                if (response && !response.complete) {
                    response.aborted = response.destroyed = true;
                    response.emit("aborted");
                    const reset = Object.assign(Error("aborted",{cause:failure}),{code:"ECONNRESET"});
                    process.nextTick(()=>{
                        if (response.listenerCount("error")) response.emit("error",reset);
                        response.emit("close");
                    });
                }
                if (req.aborted) process.nextTick(()=>req.emit("close"));
                else req.emit("close");
            };
            const channel = agent && agent._track(name,socket,error,close);
            if (!channel) socket.on("error",error).on("close",close);
            receive(socket, method, msg => {
                req.res = response = msg;
                msg.once("end",()=>{
                    detachSignal();
                    msg.destroyed = true;
                    process.nextTick(()=>msg.emit("close"));
                });
                socket.on("timeout",responseTimeout);
                active?.get("http.client.response.finish")?.publish({request:req,response:msg});
                req.emit("response", msg);
            }, e => { socket.destroy(); emitErrorEvent(req,e); },
                (msg, peer, head) => {
                    detachSignal();
                    req._released = true;
                    detachTimeout();
                    if (channel) channel.upgrade();
                    if (!req.emit("upgrade", msg, peer, head)) peer.destroy();
                }, msg => {
                    detachTimeout();
                    if (!agent || !req.writableEnded || req.headers.connection !== "keep-alive" ||
                        msg.httpVersion !== "1.1" || closes(msg.headers.connection) ||
                        msg.headers.upgrade || method === "CONNECT" ||
                        (msg.statusCode === 204 && framing(msg.headers))) return false;
                    const next=agent._release(name,socket,msg.headers,channel);
                    if (!next) return false;
                    req._released = true;
                    socket.off("drain",req._drain);
                    if (next!==true) next._assign(socket);
                    close();
                    agent.emit("free",socket,connection);
                    return true;
                },channel);
            process.nextTick(()=>{ if (!req.destroyed) req.emit("socket",socket); });
            if (req._pending) {
                let ready;
                for (const chunk of req._pending) ready=socket.write(chunk);
                req._pending=undefined;
                if (req.writableEnded) req._finishSend();
                else if (ready) process.nextTick(()=>{ if (!req.destroyed) req._drain(); });
            }
        } catch (e) { socket.destroy(e); throw e; }
    }
}

export const createServer = (options, handler) => typeof options === "function" ?
    serve(net,{},options) : serve(net,options,handler);
export const request = (...args) => send(net, globalAgent, ...args);
export const get = (...args) => request(...args).end();
export default {Agent, globalAgent, createServer, request, get, validateHeaderName, validateHeaderValue};
