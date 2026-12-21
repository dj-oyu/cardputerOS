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

// Adapted from Node.js v26.15.1 internal/http/agent. The VM's TCP table
// is shared with servers, DNS and UDP. Bound idle sockets across all hosts.
import {EventEmitter} from "node:events";
import {validateInteger} from "./validators.js";
const now = () => process.uptime()*1000;

function remove(set, name, socket) {
  const list = set[name];
  if (!list) return;
  const i = list.indexOf(socket);
  if (i !== -1) list.splice(i,1);
  if (list.length === 0) delete set[name];
}

export class Agent extends EventEmitter {
  static defaultMaxSockets = Infinity;
  requests = Object.create(null);
  #active = 0;
  #pending = 0;
  #scheduled = false;
  get totalSocketCount() { return this.#active + this.#idle.size; }
  protocol = "http:";
  defaultPort = 80;
  sockets = Object.create(null);
  freeSockets = Object.create(null);
  #idle = new Map();
  constructor(options = {}) {
    super();
    this.options = {...options};
    this.keepAlive = !!options.keepAlive;
    this.maxFreeSockets = options.maxFreeSockets ?? 4;
    this.scheduling = options.scheduling ?? "lifo";
    this.agentKeepAliveTimeoutBuffer = options.agentKeepAliveTimeoutBuffer ?? 1000;
    this.options.timeout ??= 5000;
    validateInteger(this.maxFreeSockets,"maxFreeSockets",0);
    validateInteger(this.options.timeout,"timeout",0);
    validateInteger(this.agentKeepAliveTimeoutBuffer,"agentKeepAliveTimeoutBuffer",0);
    if (!["fifo","lifo"].includes(this.scheduling)) throw new TypeError("Invalid scheduling");
    this.maxSockets = options.maxSockets ?? Agent.defaultMaxSockets;
    this.maxTotalSockets = options.maxTotalSockets ?? Infinity;
    if (this.maxSockets !== Infinity) validateInteger(this.maxSockets,"maxSockets",1);
    if (this.maxTotalSockets !== Infinity) validateInteger(this.maxTotalSockets,"maxTotalSockets",1);
  }
  _available(name) {
    return this.freeSockets[name]?.length ||
      ((this.sockets[name]?.length ?? 0) < this.maxSockets && this.totalSocketCount < this.maxTotalSockets);
  }
  _enqueue(name,req) {
    (this.requests[name] ??= []).push(req);
    this.#pending++;
    this.#wake();
  }
  _remove(name,req) {
    remove(this.requests,name,req);
    this.#pending--;
  }
  #wake() {
    if (!this.#pending || this.#scheduled) return;
    this.#scheduled=true;
    process.nextTick(()=>{
      this.#scheduled=false;
      for (const name of Object.keys(this.requests)) {
        const req=this.requests[name]?.[0];
        if (!req) continue;
        if (!this._available(name)) {
          // An idle connection for another origin must not hold the
          // last slot indefinitely, even with idle timeouts disabled.
          if ((this.sockets[name]?.length ?? 0)<this.maxSockets && this.#idle.size) {
            const socket=this.#idle.keys().next().value;
            this.#idle.get(socket).clear();
            socket.destroy();
          }
          continue;
        }
        this._remove(name,req);
        req._assign();
        this.#wake();
        return;
      }
    });
  }
  _take(name) {
    const freeSockets = this.freeSockets[name];
    while (freeSockets?.length) {
      const socket = this.scheduling === 'fifo' ? freeSockets.shift() : freeSockets.pop();
      const entry = this.#idle.get(socket);
      if (!freeSockets.length) delete this.freeSockets[name];
      entry?.clear();
      if (entry && (!entry.expires || now() < entry.expires) && socket._pool(false))
        return socket;
      socket.destroy();
    }
  }
  _track(name, socket) {
    this.#active++;
    (this.sockets[name] ??= []).push(socket);
    const forget = () => {
      socket.off("close",forget);
      remove(this.sockets,name,socket);
      this.#active--;
      this.#wake();
    };
    socket.on("close",forget);
    return forget;
  }
  _release(name, socket, headers, forget) {
    const next=this.requests[name]?.[0];
    if (next) {
      if (!socket._pool(true)) return false;
      this._remove(name,next);
      forget();
      return next;
    }
    if (!this.keepAlive || this.#idle.size >= this.maxFreeSockets) return false;
    let agentTimeout = this.options.timeout;
    const hint = /^timeout=(\d+)/i.exec(headers["keep-alive"])?.[1];
    if (hint) {
      const serverHintTimeout = Number.parseInt(hint,10)*1000 - this.agentKeepAliveTimeoutBuffer;
      if (serverHintTimeout <= 0) return false;
      if (!agentTimeout || serverHintTimeout < agentTimeout) agentTimeout = serverHintTimeout;
    }
    if (!socket._pool(true)) return false;
    forget();
    const destroy = () => socket.destroy();
    let timer;
    const clear = () => {
      clearTimeout(timer);
      socket.off("data",destroy).off("error",destroy).off("end",destroy).off("close",clear);
      this.#idle.delete(socket);
      remove(this.freeSockets,name,socket);
      this.#wake();
    };
    // Any bytes between exchanges invalidate the connection.
    socket.on("data",destroy).on("error",destroy).on("end",destroy).on("close",clear);
    socket.resume();
    if (agentTimeout) {
      timer = setTimeout(destroy,agentTimeout).unref();
    }
    this.#idle.set(socket,{clear,expires:agentTimeout ? now()+agentTimeout : 0});
    (this.freeSockets[name] ??= []).push(socket);
    return true;
  }
  destroy() {
    for (const set of [this.freeSockets,this.sockets])
      for (const sockets of Object.values(set))
        for (const socket of sockets.slice()) socket.destroy();
  }
}
Agent.prototype.getName = function getName(options = {}) {
  let name = options.host || 'localhost';

  name += ':';
  if (options.port)
    name += options.port;

  name += ':';
  if (options.localAddress)
    name += options.localAddress;

  // Pacify parallel/test-http-agent-getname by only appending
  // the ':' when options.family is set.
  if (options.family === 4 || options.family === 6)
    name += `:${options.family}`;

  if (options.socketPath)
    name += `:${options.socketPath}`;

  return name;
};
