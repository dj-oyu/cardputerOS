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

// Adapted from Node.js v26.15.1 internal/http/server.
import {active} from "./diagnostics-state.js";
import {validateInteger,getTimerDuration} from "./validators.js";
function configure(options) {
  const requestTimeout = options.requestTimeout;
  if (requestTimeout !== undefined) {
    validateInteger(requestTimeout, 'requestTimeout', 0);
    this.requestTimeout = requestTimeout;
  } else {
    this.requestTimeout = 300_000; // 5 minutes
  }

  const headersTimeout = options.headersTimeout;
  if (headersTimeout !== undefined) {
    validateInteger(headersTimeout, 'headersTimeout', 0);
    this.headersTimeout = headersTimeout;
  } else {
    this.headersTimeout = Math.min(60_000, this.requestTimeout); // Minimum between 60 seconds or requestTimeout
  }

  if (this.requestTimeout > 0 && this.headersTimeout > 0 && this.headersTimeout > this.requestTimeout) {
    throw Object.assign(new RangeError('headersTimeout exceeds requestTimeout'), {code:'ERR_OUT_OF_RANGE'});
  }

  const keepAliveTimeout = options.keepAliveTimeout;
  if (keepAliveTimeout !== undefined) {
    validateInteger(keepAliveTimeout, 'keepAliveTimeout', 0);
    this.keepAliveTimeout = keepAliveTimeout;
  } else {
    this.keepAliveTimeout = 5_000; // 5 seconds;
  }

  const keepAliveTimeoutBuffer = options.keepAliveTimeoutBuffer;
  if (keepAliveTimeoutBuffer !== undefined) {
    validateInteger(keepAliveTimeoutBuffer, 'keepAliveTimeoutBuffer', 0);
    this.keepAliveTimeoutBuffer = keepAliveTimeoutBuffer;
  } else {
    this.keepAliveTimeoutBuffer = 1000;
  }
  this.maxRequestsPerSocket = 0;
}

const barrier = new Uint8Array();

export function installServer(server, secure, options, receive, Response, closes) {
  configure.call(server,options);
  server.timeout = 0;
  server.setTimeout = function setTimeout(msecs,callback) {
    this.timeout = getTimerDuration(msecs);
    if (callback) this.on("timeout",callback);
    return this;
  };
  const connections = new Set();
  server.closeAllConnections = function closeAllConnections() {
    for (const state of connections) state.socket.destroy();
  };
  server.closeIdleConnections = function closeIdleConnections() {
    for (const state of connections) {
      if (state.idle) state.socket.destroy();
    }
  };
  // Start draining before net.Server waits for the last accepted peer.
  const close = server.close;
  server.close = function(callback) {
    close.call(this,callback);
    for (const state of connections) state.closing = true;
    this.closeIdleConnections();
    return this;
  };
  server.on(secure ? "secureConnection" : "connection", socket => {
    const state = {socket, idle:true, closing:false, requestsCount:0};
    connections.add(state);
    let idleTimer, headerTimer, requestTimer, bodyDeadline;
    // Keep one listener pair for the connection. The current parser can
    // yield to a one-read pipelining buffer while the response drains.
    const reader = {};
    function data(bytes) {
      if (state.idle) {
        if (state.requestsCount) begin();
        else state.idle = false;
      }
      reader.data?.(bytes);
    }
    function end() { reader.end?.(); }
    let incoming, outgoing;
    // Node.js internal/http/server.socketOnTimeout: only an unhandled
    // inactivity timeout closes the connection automatically.
    function socketOnTimeout() {
      const reqTimeout = incoming && !incoming.complete && incoming.emit("timeout",socket);
      const resTimeout = outgoing && !outgoing._released && outgoing.emit("timeout",socket);
      const serverTimeout = server.emit("timeout",socket);
      if (!reqTimeout && !resTimeout && !serverTimeout) socket.destroy();
    }
    socket.on("timeout",socketOnTimeout);
    const fail = err => {
      socket.destroy();
      server.emit("clientError",err,socket);
    };
    const timeout = () => fail(Object.assign(Error("Request timeout"),{code:"ERR_HTTP_REQUEST_TIMEOUT"}));
    function cleanup() {
      connections.delete(state);
      clearTimeout(idleTimer);
      clearTimeout(headerTimer);
      clearTimeout(requestTimer);
      socket.off("error",fail).off("close",cleanup);
      socket.off("data",data).off("end",end);
      socket.off("timeout",socketOnTimeout).setTimeout(0);
    }
    socket.on("error",fail).on("close",cleanup);
    socket.on("data",data).on("end",end);
    function begin() {
      state.idle = false;
      clearTimeout(idleTimer);
      if (server.timeout) socket.setTimeout(server.timeout);
      // Only arm the earlier deadline. Keep the original request start
      // time for a body that arrives after the header timer is cancelled.
      const {headersTimeout,requestTimeout} = server;
      bodyDeadline = 0;
      if (headersTimeout && (!requestTimeout || headersTimeout < requestTimeout)) {
        headerTimer = setTimeout(timeout,headersTimeout).unref();
        if (requestTimeout) bodyDeadline = process.uptime()*1000 + requestTimeout;
      } else if (requestTimeout) requestTimer = setTimeout(timeout,requestTimeout).unref();
    }
    function next(head) {
      let response, complete = false, flushed = false, queued;
      // Buffer at most one TCP read. Keep receiving FIN/errors until
      // there is actual pipelined data to hold for the next parser.
      function hold(bytes) {
        reader.data = undefined;
        queued = bytes;
        socket.pause();
      }
      function advance() {
        if (!complete || !flushed || socket.destroyed || socket._ending) return;
        incoming = outgoing = undefined;
        socket.setTimeout(0);
        if (state.closing || response.headers.connection !== "keep-alive") {
          socket.resume().end();
          return;
        }
        socket.resume();
        next(queued);
      }
      function resOnFinish() {
        active?.get("http.server.response.finish")?.publish({request:incoming,response,socket,server});
        const res = response;
        socket.off("drain",res._drain);
        if (!complete) socket.resume();
        socket.write(barrier, () => {
          res._released = true;
          res.emit("close");
          flushed = true;
          advance();
        });
      }
      if (head && !head.length) {
        state.idle = true;
        const {keepAliveTimeout,keepAliveTimeoutBuffer} = server;
        if (keepAliveTimeout)
          idleTimer = setTimeout(()=>socket.destroy(),keepAliveTimeout + keepAliveTimeoutBuffer).unref();
      } else {
        begin();
        if (!head) state.idle = true;
      }
      const feed = receive(socket,null,req => {
        clearTimeout(headerTimer);
        headerTimer = undefined;
        if (bodyDeadline && (req.headers["transfer-encoding"] || +req.headers["content-length"] > 0)) {
          const left = Math.max(1,Math.ceil(bodyDeadline - process.uptime()*1000));
          requestTimer = setTimeout(timeout,left).unref();
        }
        state.requestsCount++;
        const max = server.maxRequestsPerSocket;
        response = new Response(socket,req.method);
        active?.get("http.server.response.created")?.publish({request:req,response});
        incoming = req;
        outgoing = response;
        response.shouldKeepAlive = !state.closing && req.httpVersion === "1.1" &&
          !closes(req.headers.connection) && !(max > 0 && state.requestsCount >= max);
        response._keepAliveTimeout = server.keepAliveTimeout;
        response.once("finish",resOnFinish);
        active?.get("http.server.request.start")?.publish({request:req,response,socket,server});
        server.emit("request",req,response);
      },fail,(req,peer,bytes)=>{
        cleanup();
        if (!server.emit("upgrade",req,peer,bytes)) peer.destroy();
      },(req,rest)=>{
        clearTimeout(requestTimer);
        requestTimer = undefined;
        complete = true;
        queued = rest;
        if (rest.length) socket.pause();
        else if (!flushed) { reader.data = hold; socket.resume(); }
        advance();
      },reader);
      if (head?.length) feed(head);
    }
    next();
  });
}
