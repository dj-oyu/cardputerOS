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

// Adapted from Node.js v26.15.1 lib/dgram.js. The VM handles DNS and
// binding asynchronously and lwIP copies each payload into a pbuf.
import {EventEmitter,addAbortListener} from "node:events";
import {lookupIPv4,openDatagram} from "node:net";
import {ERR_INVALID_ARG_TYPE,validateNumber} from "./validators.js";
const kStateSymbol = Symbol("state");
const ArrayIsArray = Array.isArray, isArrayBufferView = ArrayBuffer.isView;
const failure = code => Object.assign(new Error(code),{code});
function ERR_BUFFER_OUT_OF_BOUNDS(name) {
  return Object.assign(new RangeError(name),{code:"ERR_BUFFER_OUT_OF_BOUNDS"});
}
function ERR_SOCKET_DGRAM_IS_CONNECTED() { return failure("ERR_SOCKET_DGRAM_IS_CONNECTED"); }
function validateString(value,name) {
  if (typeof value !== "string") throw new ERR_INVALID_ARG_TYPE(name,"string");
}
function validatePort(value,name,zero=true) {
  const port = Number(value);
  if ((typeof value !== "number" && typeof value !== "string") ||
      !Number.isInteger(port) || port < (zero ? 0 : 1) || port > 65535)
    throw Object.assign(new RangeError(name),{code:"ERR_SOCKET_BAD_PORT"});
  return port;
}
function healthCheck(self) {
  if (self[kStateSymbol].closed || self[kStateSymbol].closing) throw failure("ERR_SOCKET_DGRAM_NOT_RUNNING");
}
const BIND_STATE_UNBOUND = 0;
const BIND_STATE_BINDING = 1;
const BIND_STATE_BOUND = 2;

const CONNECT_STATE_DISCONNECTED = 0;
const CONNECT_STATE_CONNECTING = 1;
const CONNECT_STATE_CONNECTED = 2;
export function createSocket(type, listener) { return new Socket(type,listener); }
export class Socket extends EventEmitter {
  constructor(type,listener) {
    super();
    const options = typeof type === "object" ? type : {type};
    if (options?.type !== "udp4") throw failure("ERR_SOCKET_BAD_TYPE");
    if (options.reusePort || options.lookup || options.recvBufferSize || options.sendBufferSize)
      throw failure("ERR_NOT_SUPPORTED");
    this.type = options.type;
    const state = this[kStateSymbol] = {
      bindState:BIND_STATE_UNBOUND, connectState:CONNECT_STATE_DISCONNECTED,
      closed:false, closing:false, handle:null, queue:[], sends:0, bytes:0, reuse:!!options.reuseAddr
    };
    if (listener) this.on("message",listener);
    if (options.signal) state.abort = addAbortListener(options.signal,()=>{
      if (!state.closed && !state.closing) this.close();
    });
  }

  ref() {
    const state = this[kStateSymbol];
    state.unref = false;
    state.handle?.ref();
    return this;
  }
  unref() {
    const state = this[kStateSymbol];
    state.unref = true;
    state.handle?.unref();
    return this;
  }

  bind(port=0,address,callback) {
    healthCheck(this);
    const state = this[kStateSymbol];
    if (state.bindState !== BIND_STATE_UNBOUND) throw failure("ERR_SOCKET_ALREADY_BOUND");
    if (typeof port === "function") { callback=port; port=0; }
    if (typeof address === "function") { callback=address; address=undefined; }
    if (port && typeof port === "object") {
      if (port.fd != null) throw failure("ERR_NOT_SUPPORTED");
      address=port.address;
      port=port.port ?? 0;
    }
    port=validatePort(port,"Port");
    state.bindState=BIND_STATE_BINDING;
    const fail = err => {
      if (state.closed) return;
      state.bindState=BIND_STATE_UNBOUND;
      state.connectState=CONNECT_STATE_DISCONNECTED;
      const pending=state.queue.splice(0);
      for (const job of pending) job.onError?.(err,undefined,true);
      this.emit("error",err);
    };
    lookupIPv4(address || "0.0.0.0").then(({address:ip})=>{
      if (state.closed) return;
      try { state.handle=openDatagram(ip,port,this,state.reuse); }
      catch(err) { fail(err); return; }
      if (state.unref) state.handle.unref();
      state.local={address:ip,port:state.handle.port,family:"IPv4"};
      state.bindState=BIND_STATE_BOUND;
      if (callback) this.once("listening",callback);
      const pending=state.queue.splice(0);
      for (const job of pending) job.run();
      this.emit("listening");
    },fail);
    return this;
  }

  #option(name,value,iface) {
    healthCheck(this);
    const state = this[kStateSymbol];
    if (state.bindState===BIND_STATE_BINDING) throw failure("EBADF");
    if (!state.handle) {
      const address = "0.0.0.0";
      state.handle = openDatagram(address,0,this,state.reuse);
      if (state.unref) state.handle.unref();
      state.local = {address,port:state.handle.port,family:"IPv4"};
      state.bindState = BIND_STATE_BOUND;
      process.nextTick(()=>{ if (!state.closed) this.emit("listening"); });
    }
    state.handle.option(name,value,iface);
  }
  #membership(name,group,iface="0.0.0.0") {
    if (!group) throw failure("ERR_MISSING_ARGS");
    validateString(group,"multicastAddress");
    validateString(iface,"interfaceAddress");
    this.#option(name,group,iface);
  }
  addMembership(group,iface) { this.#membership("Join",group,iface); }
  dropMembership(group,iface) { this.#membership("Leave",group,iface); }
  setMulticastInterface(address) {
    validateString(address,"interfaceAddress");
    this.#option("Interface",address,"0.0.0.0");
  }
  setMulticastLoopback(arg) {
    this.#option("Loop",arg ? 1 : 0);
    return arg;
  }
  #ttl(name,ttl) {
    validateNumber(ttl,"ttl");
    if (!Number.isInteger(ttl) || ttl<1 || ttl>255) throw failure("EINVAL");
    this.#option(name,ttl);
    return ttl;
  }
  setTTL(ttl) { return this.#ttl("TTL",ttl); }
  setMulticastTTL(ttl) { return this.#ttl("MulticastTTL",ttl); }

  address() {
    healthCheck(this);
    if (!this[kStateSymbol].local) throw failure("EBADF");
    return {...this[kStateSymbol].local};
  }

  connect(port,address,callback) {
    healthCheck(this);
    port=validatePort(port,"Port",false);
    if (typeof address === "function") { callback=address; address=undefined; }
    const state=this[kStateSymbol];
    if (state.connectState !== CONNECT_STATE_DISCONNECTED) throw new ERR_SOCKET_DGRAM_IS_CONNECTED();
    state.connectState=CONNECT_STATE_CONNECTING;
    const fail = err => {
      state.connectState=CONNECT_STATE_DISCONNECTED;
      if (!state.closed) this.emit("error",err);
    };
    const run = () => lookupIPv4(address || "127.0.0.1").then(({address:ip})=>{
      if (state.closed) return;
      try { state.handle.peer(ip,port); }
      catch(err) { fail(err); return; }
      state.remote={address:ip,port,family:"IPv4"};
      state.connectState=CONNECT_STATE_CONNECTED;
      if (callback) this.once("connect",callback);
      this.emit("connect");
    },fail);
    if (state.bindState === BIND_STATE_UNBOUND) this.bind();
    if (state.bindState === BIND_STATE_BOUND) run();
    else state.queue.push({run});
  }

  remoteAddress() {
    healthCheck(this);
    if (!this[kStateSymbol].remote) throw failure("ERR_SOCKET_DGRAM_NOT_CONNECTED");
    return {...this[kStateSymbol].remote};
  }

  disconnect() {
    this.remoteAddress();
    const state=this[kStateSymbol];
    state.handle.peer("0.0.0.0",0);
    state.remote=null;
    state.connectState=CONNECT_STATE_DISCONNECTED;
  }

  getSendQueueSize() { return this[kStateSymbol].bytes; }
  getSendQueueCount() { return this[kStateSymbol].sends; }
  close(callback) {
    healthCheck(this);
    const state=this[kStateSymbol];
    if (callback) this.once("close",callback);
    state.closing=true;
    if (!state.sends) finishClose(this);
    return this;
  }
}
function finishClose(self) {
  const state=self[kStateSymbol];
  state.closed=true;
  state.abort?.[Symbol.dispose]();
  state.handle?.close();
  state.queue.length=0;
  process.nextTick(socketCloseNT,self);
}
function socketCloseNT(self) {
  self.emit('close');
}
function sliceBuffer(buffer, offset, length) {
  if (typeof buffer === 'string') {
    buffer = Buffer.from(buffer);
  } else if (!isArrayBufferView(buffer)) {
    throw new ERR_INVALID_ARG_TYPE('buffer',
                                   ['Buffer',
                                    'TypedArray',
                                    'DataView',
                                    'string'],
                                   buffer);
  }

  offset = offset >>> 0;
  length = length >>> 0;
  if (offset > buffer.byteLength) {
    throw new ERR_BUFFER_OUT_OF_BOUNDS('offset');
  }

  if (offset + length > buffer.byteLength) {
    throw new ERR_BUFFER_OUT_OF_BOUNDS('length');
  }

  return Buffer.from(buffer.buffer, buffer.byteOffset + offset, length);
}


function fixBufferList(list) {
  const newlist = new Array(list.length);

  for (let i = 0, l = list.length; i < l; i++) {
    const buf = list[i];
    if (typeof buf === 'string')
      newlist[i] = Buffer.from(buf);
    else if (Buffer.isBuffer(buf))
      newlist[i] = buf;
    else if (!isArrayBufferView(buf))
      return null;
    else
      newlist[i] = Buffer.from(buf.buffer, buf.byteOffset, buf.byteLength);
  }

  return newlist;
}
Socket.prototype.send = function(buffer,
                                 offset,
                                 length,
                                 port,
                                 address,
                                 callback) {

  let list;
  const state = this[kStateSymbol];
  const connected = state.connectState === CONNECT_STATE_CONNECTED;
  if (!connected) {
    if (address || (port && typeof port !== 'function')) {
      buffer = sliceBuffer(buffer, offset, length);
    } else {
      callback = port;
      port = offset;
      address = length;
    }
  } else {
    if (typeof length === 'number') {
      buffer = sliceBuffer(buffer, offset, length);
      if (typeof port === 'function') {
        callback = port;
        port = null;
      }
    } else {
      callback = offset;
    }

    if (port || address)
      throw new ERR_SOCKET_DGRAM_IS_CONNECTED();
  }

  if (!ArrayIsArray(buffer)) {
    if (typeof buffer === 'string') {
      list = [ Buffer.from(buffer) ];
    } else if (!isArrayBufferView(buffer)) {
      throw new ERR_INVALID_ARG_TYPE('buffer',
                                     ['Buffer',
                                      'TypedArray',
                                      'DataView',
                                      'string'],
                                     buffer);
    } else {
      list = [ buffer ];
    }
  } else if (!(list = fixBufferList(buffer))) {
    throw new ERR_INVALID_ARG_TYPE('buffer list arguments',
                                   ['Buffer',
                                    'TypedArray',
                                    'DataView',
                                    'string'],
                                   buffer);
  }

  if (!connected)
    port = validatePort(port, 'Port', false);

  // Normalize callback so it's either a function or undefined but not anything
  // else.
  if (typeof callback !== 'function')
    callback = undefined;

  if (typeof address === 'function') {
    callback = address;
    address = undefined;
  } else if (address != null) {
    validateString(address, 'address');
  }

  healthCheck(this);
  if (list.length === 0) list.push(Buffer.alloc(0));
  const size = list.reduce((sum,buf)=>sum+buf.byteLength,0);
  if (size > 65507) {
    const err = failure("EMSGSIZE");
    if (callback) process.nextTick(callback,err);
    else process.nextTick(()=>this.emit("error",err));
    return;
  }
  const data = list.length === 1 ? list[0] : Buffer.concat(list,size);
  const target = connected ? state.remote : {address:address || "127.0.0.1",port};
  const done = (err,n,bindingFailed=false) => {
    state.sends--;
    state.bytes-=size;
    if (state.closing && !state.sends) finishClose(this);
    if (callback) callback(err,n);
    else if (err && !bindingFailed) this.emit("error",err);
  };
  const send = ip => {
    let n;
    try {
      if (data.byteLength !== size) throw failure("ERR_BUFFER_OUT_OF_BOUNDS");
      n = state.handle.send(ip,target.port,new Uint8Array(data.buffer,data.byteOffset,data.byteLength));
    } catch (err) { done(err); return; }
    done(null,n);
  };
  const run = () => connected ? process.nextTick(send,target.address) :
    lookupIPv4(target.address).then(({address:ip})=>send(ip),done);
  if (state.bindState === BIND_STATE_UNBOUND) this.bind();
  state.sends++;
  state.bytes+=size;
  if (state.bindState === BIND_STATE_BOUND) run();
  else state.queue.push({run,onError:done});
};
export default {Socket,createSocket};
