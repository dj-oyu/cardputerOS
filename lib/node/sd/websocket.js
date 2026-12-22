(function () {
    const frame = globalThis.__wsFrame;
    delete globalThis.__wsFrame;

    const CONNECTING = 0, OPEN = 1, CLOSING = 2, CLOSED = 3;

    function hrefOf(v) {
        if (v && typeof v.href === "string") return v.href;
        return String(v);
    }

    function WebSocket(url, protocolsOrOptions) {
        if (!(this instanceof WebSocket)) throw new TypeError("Constructor WebSocket requires 'new'");
        let protocols = [];
        let tls = null;
        if (typeof protocolsOrOptions === "string") protocols = [protocolsOrOptions];
        else if (Array.isArray(protocolsOrOptions)) protocols = protocolsOrOptions.map(String);
        else if (protocolsOrOptions && typeof protocolsOrOptions === "object") {
            tls = protocolsOrOptions.tls || null;
            const p = protocolsOrOptions.protocols;
            if (typeof p === "string") protocols = [p];
            else if (Array.isArray(p)) protocols = p.map(String);
        }
        const href = hrefOf(url);
        if (!/^wss?:\/\//i.test(href)) throw new TypeError("WebSocket URL must be ws:// or wss://");
        this.url = href;
        this.readyState = CONNECTING;
        this.protocol = "";
        this.binaryType = "arraybuffer";
        this.extensions = "";
        this.onopen = null;
        this.onmessage = null;
        this.onerror = null;
        this.onclose = null;
        EventTarget.call(this); // generic listener registry (`_et`) for inherited EventTarget methods
        this._id = connect(this, new URL(href), protocols, tls);
    }

    Object.defineProperty(WebSocket.prototype, "bufferedAmount", {
        get() { return this._id === undefined ? 0 : (this._id.socket?.writableLength || 0); },
    });

    WebSocket.prototype.send = function (data) {
        if (this.readyState === CONNECTING) throw new InvalidStateError("WebSocket is not open: readyState 0 (CONNECTING)");
        if (this.readyState >= CLOSING) return; // browsers silently drop sends after CLOSED
        let opcode;
        let payload;
        if (typeof data === "string") { opcode = 1; payload = data; }
        else if (data instanceof ArrayBuffer) { opcode = 2; payload = new Uint8Array(data); }
        else if (ArrayBuffer.isView(data)) { opcode = 2; payload = data; }
        else { opcode = 1; payload = String(data); }
        this._id.send(payload, opcode);
    };

    WebSocket.prototype.close = function (code, reason) {
        if (this.readyState >= CLOSING) return;
        if (this.readyState === CONNECTING) {
            // Browsers abort a CONNECTING socket without a wire handshake.
            this.readyState = CLOSED;
            this._id.stop();
            this._dispatch("close", { code: 1006, reason: "", wasClean: false });
            return;
        }
        if (code === undefined && reason === undefined) { code = 1000; reason = ""; }
        if (!Number.isInteger(code) || (code !== 1000 && (code < 3000 || code > 4999))) throw new InvalidStateError("close() code " + code + " is not overridable");
        const r = reason === undefined ? "" : String(reason);
        const text = Buffer.from(r);
        if (text.length > 123) throw new SyntaxError("Close reason exceeds 123 bytes");
        this.readyState = CLOSING;
        this._id.close(Buffer.concat([Uint8Array.of(code >> 8, code), text]));
    };

    WebSocket.prototype._dispatch = function (type, event) {
        event = Object.assign(new Event(type), event);
        event.target = this;
        event.currentTarget = this;
        const handler = this["on" + type];
        if (typeof handler === "function") handler.call(this, event);
        // Shared EventTarget fire core: `once` honoured, stopImmediatePropagation respected.
        // Errors propagate like the historical pump (swallowErrors = false).
        this.__czFire(type, event, false);
    };

    function InvalidStateError(msg) {
        const e = new Error(msg);
        e.name = "InvalidStateError";
        return e;
    }

    WebSocket.CONNECTING = CONNECTING;
    WebSocket.OPEN = OPEN;
    WebSocket.CLOSING = CLOSING;
    WebSocket.CLOSED = CLOSED;

    function dispatch(ws, ev) {
        switch (ev.kind) {
            case "open":
                ws.readyState = OPEN;
                ws.protocol = ev.protocol || "";
                ws._dispatch("open", {});
                return true;
            case "text":
                if (ws.readyState !== OPEN) return true;
                ws._dispatch("message", { data: ev.text });
                return true;
            case "binary": {
                if (ws.readyState !== OPEN) return true;
                let data = ev.value;
                if (ws.binaryType === "arraybuffer") data = data.buffer;
                ws._dispatch("message", { data });
                return true;
            }
            case "close":
                ws._id = undefined;
                ws.readyState = CLOSED;
                ws._dispatch("close", { code: ev.code, reason: ev.reason, wasClean: ev.wasClean });
                return true;
            case "error":
                ws._dispatch("error", { message: ev.message });
                return true;
            default:
                return false;
        }
    };

    const limit = 16 * 1024 * 1024;
    const text = bytes => new TextDecoder("utf8",{fatal:true,ignoreBOM:true}).decode(bytes);
    function connect(ws, url, protocols, tls) {
        if (url.hash || new Set(protocols).size !== protocols.length ||
            protocols.some(p=>!/^[!#$%&'*+.^_\x60|~0-9a-z-]+$/i.test(p)))
            throw new SyntaxError("Invalid WebSocket URL or protocols");
        let req, stopped = false, reply;
        let timer;
        const session = {
            stop() {
                stopped = true;
                clearTimeout(timer);
                req?.destroy();
            },
            send(data, opcode) {
                const bytes = typeof data === "string" ? Buffer.from(data) :
                    new Uint8Array(data.buffer,data.byteOffset,data.byteLength);
                session.socket.write(frame(bytes,opcode));
            },
            close(data) {
                session.send(data,8);
                timer = setTimeout(() => fail(Error("WebSocket close timeout")), 5000);
            }
        };
        function fail(error) {
            if (stopped) return;
            session.stop();
            try { dispatch(ws,{kind:"error",message:error.message}); }
            finally { dispatch(ws,{kind:"close",code:1006,reason:"",wasClean:false}); }
        }
        const secure = url.protocol === "wss:";
        const key = crypto.getRandomValues(new Uint8Array(16)).toBase64();
        const accept = frame(key,0);
        timer = setTimeout(() => fail(Error("WebSocket upgrade timeout")), 30000);
        const headers = {Upgrade:"websocket","Sec-WebSocket-Version":"13","Sec-WebSocket-Key":key};
        if (protocols.length) headers["Sec-WebSocket-Protocol"] = protocols.join(", ");
        import(secure ? "node:https" : "node:http").then(web => {
            if (stopped) return;
            req = web.request({hostname:url.hostname,port:url.port || (secure ? 443 : 80),
                path:url.pathname+url.search,headers,ca:tls?.ca,handshakeTimeout:tls?.handshakeTimeout,
                rejectUnauthorized:tls?.rejectUnauthorized});
            req.on("error",fail);
            req.on("close",() => {
                if (stopped) return;
                if (!reply) return fail(Error("WebSocket disconnected"));
                stopped = true;
                clearTimeout(timer);
                dispatch(ws,reply);
            });
            req.on("response",msg=>fail(Error("WebSocket upgrade refused: "+msg.statusCode)));
            req.on("upgrade",(msg, socket, head) => {
                const h = msg.headers, protocol = h["sec-websocket-protocol"];
                if (msg.httpVersion !== "1.1" || h.upgrade?.toLowerCase() !== "websocket" ||
                    !h.connection?.toLowerCase().split(",").some(t=>t.trim()==="upgrade") ||
                    h["sec-websocket-accept"] !== accept || h["sec-websocket-extensions"] !== undefined ||
                    (protocols.length ? !protocols.includes(protocol) : protocol !== undefined))
                    return fail(Error("Invalid WebSocket upgrade"));
                clearTimeout(timer);
                session.socket = socket;
                socket.on("data",receive);
                dispatch(ws,{kind:"open",protocol});
                if (head.length) receive(head);
            });
            req.end();
        }).catch(fail);

        const header = new Uint8Array(14);
        let got = 0, need = 2, payload, filled = 0, fragmented = 0, size = 0;
        let message;
        function receive(bytes) {
            try {
                let at = 0;
                while (at < bytes.length && !stopped && !reply) {
                    if (!payload) {
                        const n = Math.min(need-got,bytes.length-at);
                        header.set(bytes.subarray(at,at+n),got);
                        got += n;
                        at += n;
                        if (got < need) return;
                        const length = frame(header,-got);
                        if (length === -1) throw Error("Invalid WebSocket header");
                        if (length < 0) { need = -length; continue; }
                        const op = header[0]&15;
                        if (op < 8 && !!fragmented !== (op === 0))
                            throw Error("Invalid WebSocket continuation");
                        if (op < 8 && size+length > limit) throw Error("Message too large");
                        if (op === 0) {
                            // Grow one message buffer instead of retaining a view
                            // and allocation for every fragment. Control frames
                            // have separate payloads and can arrive mid-message.
                            const end = size+length;
                            const capacity = header[0]&128 ? end :
                                Math.min(limit,Math.max(end,256,message.byteLength*2));
                            if (end > message.byteLength || (header[0]&128 && end !== message.byteLength))
                                message = message.transfer(capacity);
                            payload = new Uint8Array(message,size,length);
                        } else payload = new Uint8Array(length);
                    }
                    const n = Math.min(payload.length-filled,bytes.length-at);
                    payload.set(bytes.subarray(at,at+n),filled);
                    filled += n;
                    at += n;
                    if (filled !== payload.length) return;
                    deliver(header[0]&15, !!(header[0]&128), payload);
                    got = filled = 0;
                    need = 2;
                    payload = null;
                }
            } catch (error) { fail(error); }
        }
        function deliver(op, fin, data) {
            if (op === 9) return session.send(data,10);
            if (op === 10) return;
            if (op === 8) {
                const code = data.length ? data[0]*256+data[1] : 1005;
                if (data.length === 1 || (data.length && !(code>=3000 && code<=4999) &&
                    !(code>=1000 && code<=1014 && ![1004,1005,1006].includes(code))))
                    throw Error("Invalid WebSocket close");
                reply = {kind:"close",code,reason:text(data.subarray(2)),wasClean:true};
                if (ws.readyState === OPEN) session.close(data);
                ws.readyState = CLOSING;
                session.socket.end();
                return;
            }
            if (!fin || fragmented) {
                fragmented ||= op;
                message = data.buffer;
                size += data.length;
                if (!fin) return;
                op = fragmented;
                data = new Uint8Array(message);
                message = undefined;
                fragmented = size = 0;
            }
            dispatch(ws,op === 1 ? {kind:"text",text:text(data)} : {kind:"binary",value:data});
        }
        return session;
    }
    Object.setPrototypeOf(WebSocket.prototype, EventTarget.prototype);
    globalThis.WebSocket = WebSocket;
})();
