// Copyright Joyent, Inc. and other Node contributors.
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including
// without limitation the rights to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to permit
// persons to whom the Software is furnished to do so, subject to the
// following conditions:
//
// The above copyright notice and this permission notice shall be included
// in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
// OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
// MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN
// NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
// DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
// OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
// USE OR OTHER DEALINGS IN THE SOFTWARE.


// Adapted from Node.js _http_outgoing and _http_incoming.
import {Events} from "node:net";
export const token = /^[!#$%&'*+.^_\x60|~0-9A-Za-z-]+$/;
const single = new Set(["age","authorization","content-type","etag","expires","from",
    "if-modified-since","if-unmodified-since","last-modified","location","max-forwards",
    "proxy-authorization","referer","retry-after","server","user-agent"]);
const framing = new Set(["host","content-length","transfer-encoding"]);
function error(code,message) { return Object.assign(new TypeError(message),{code}); }
export function validateHeaderName(name, label="Header name") {
    if (typeof name !== "string" || !token.test(name))
        throw error("ERR_INVALID_HTTP_TOKEN",label+" must be a valid HTTP token");
}
function checked(name,value) {
    if (value === undefined) throw error("ERR_HTTP_INVALID_HEADER_VALUE","Undefined value for "+name);
    const text = String(value);
    if (/[^\t\x20-\x7e]/.test(text)) throw error("ERR_INVALID_CHAR","Invalid character in "+name);
    return text;
}
export function validateHeaderValue(name,value) {
    if (Array.isArray(value)) {
        for (const v of value) checked(name,v);
    } else checked(name,value);
}
function keyOf(name) {
    if (typeof name !== "string") throw error("ERR_INVALID_ARG_TYPE","Expected a header name");
    return name.toLowerCase();
}
function writable(msg) {
    if (msg.headersSent) throw error("ERR_HTTP_HEADERS_SENT","Headers already sent");
}
export function incoming(msg,text,trailer=false) {
    const i = text.indexOf(":");
    if (i <= 0) throw Error("Invalid HTTP message");
    const name = text.slice(0,i);
    incomingField(msg,name,checked(name,text.slice(i+1)).trim(),trailer);
}
// The native head scanner has already checked value bytes and stripped OWS.
export function incomingField(msg,name,value,trailer=false) {
    validateHeaderName(name);
    const map = trailer ? msg.trailers : msg.headers;
    const key = name.toLowerCase();
    if (framing.has(key) && (trailer || key in map)) throw Error("Invalid HTTP message");
    (trailer ? msg.rawTrailers : msg.rawHeaders).push(name,value);
    if (key === "set-cookie") (map[key] ??= []).push(value);
    else if (!(key in map)) map[key] = value;
    else if (!single.has(key)) map[key] += (key === "cookie" ? "; " : ", ") + value;
}
export function distinct(raw) {
    const result = Object.create(null);
    for (let i=0;i<raw.length;i+=2) (result[raw[i].toLowerCase()] ??= []).push(raw[i+1]);
    return result;
}
function line(name,value) { return name+": "+checked(name,value)+"\r\n"; }
export class HeaderMessage extends Events {
    #fields = new Map();
    setHeader(name,value) {
        writable(this);
        validateHeaderName(name);
        validateHeaderValue(name,value);
        this.#fields.set(name.toLowerCase(),{name,value});
        return this;
    }
    appendHeader(name,value) {
        writable(this);
        validateHeaderName(name);
        const field = this.#fields.get(name.toLowerCase());
        if (!field) return this.setHeader(name,value);
        validateHeaderValue(name,value);
        if (!Array.isArray(field.value)) field.value = [field.value];
        if (Array.isArray(value)) {
            for (let i=0,n=value.length;i<n;i++) field.value.push(value[i]);
        } else field.value.push(value);
        return this;
    }
    setHeaders(headers) {
        writable(this);
        if (typeof headers?.keys !== "function" || typeof headers.get !== "function")
            throw error("ERR_INVALID_ARG_TYPE","Expected Headers or Map");
        let cookies;
        for (const [name,value] of headers) {
            if (name === "set-cookie") {
                cookies ??= [];
                if (Array.isArray(value)) cookies.push(...value);
                else cookies.push(value);
            } else this.setHeader(name,value);
        }
        if (cookies) this.setHeader("set-cookie",cookies);
        return this;
    }
    getHeader(name) { return this.#fields.get(keyOf(name))?.value; }
    hasHeader(name) { return this.#fields.has(keyOf(name)); }
    getHeaderNames() { return Array.from(this.#fields.keys()); }
    getRawHeaderNames() { return Array.from(this.#fields.values(),entry=>entry.name); }
    getHeaders() {
        const result = Object.create(null);
        for (const [key,field] of this.#fields) result[key] = field.value;
        return result;
    }
    removeHeader(name) {
        writable(this);
        this.#fields.delete(keyOf(name));
    }
    _setPairs(headers) {
        if (!Array.isArray(headers)) {
            for (const [name,value] of Object.entries(headers ?? {})) this.setHeader(name,value);
        } else {
            if (headers.length%2) throw error("ERR_INVALID_ARG_VALUE","Incomplete header pair");
            for (let i=0;i<headers.length;i+=2) this.removeHeader(headers[i]);
            for (let i=0;i<headers.length;i+=2) this.appendHeader(headers[i],headers[i+1]);
        }
    }
    _wireHeaders() {
        // getHeaders() is shallow. Snapshot and check mutable arrays again
        // before determining framing, including single-element arrays.
        const out = Object.create(null);
        for (const [key,{value}] of this.#fields) {
            if (!Array.isArray(value)) out[key] = checked(key,value);
            else {
                const values = Array.from(value,v=>checked(key,v));
                if (framing.has(key) && values.length !== 1) throw Error("Invalid HTTP message");
                if (!values.length) continue;
                out[key] = values.length === 1 ? values[0] :
                    key === "cookie" ? values.join("; ") : values;
            }
        }
        return out;
    }
    _fields(headers) {
        let fields = "";
        for (const key of Object.keys(headers)) {
            const name = this.#fields.get(key)?.name ?? key;
            const value = headers[key];
            if (!Array.isArray(value)) {
                fields += name+": "+value+"\r\n";
                if (fields.length > 16384) throw Error("Invalid HTTP message");
                continue;
            }
            for (const v of value) {
                fields += name+": "+v+"\r\n";
                if (fields.length > 16384) throw Error("Invalid HTTP message");
            }
        }
        return fields;
    }
    flushHeaders() { this._start(); }
    addTrailers(headers) {
        let text = "";
        for (const [name,value] of Array.isArray(headers) ? headers : Object.entries(headers)) {
            validateHeaderName(name,"Trailer name");
            if (framing.has(name.toLowerCase())) throw Error("Invalid HTTP trailer");
            for (const v of Array.isArray(value) ? value : [value]) {
                text += line(name,v);
                if (text.length > 16380) throw Error("Invalid HTTP trailer");
            }
        }
        this._trailers = text;
    }
}
