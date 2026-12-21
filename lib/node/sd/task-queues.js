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

// Adapted from Node.js v26.15.1 internal/process/task_queues and
// internal/fixed_queue. QuickJS owns microtasks and the host checks
// unhandled rejections only after both queues settle.
((scheduleTicks,frame) => {
'use strict';
const ArrayPrototypeFill = Function.prototype.call.bind(Array.prototype.fill);
// Small blocks shared with events.on iterators, including their free list.
const kSize = 32;
const kMask = kSize - 1;

class FixedCircularBuffer {
  constructor() {
    this.bottom = 0;
    this.top = 0;
    this.list = ArrayPrototypeFill(new Array(kSize), undefined);
    this.next = null;
  }

  isEmpty() {
    return this.top === this.bottom;
  }

  isFull() {
    return ((this.top + 1) & kMask) === this.bottom;
  }

  push(data) {
    this.list[this.top] = data;
    this.top = (this.top + 1) & kMask;
  }

  unshift(data) {
    this.bottom = (this.bottom - 1) & kMask;
    this.list[this.bottom] = data;
  }

  shift() {
    const nextItem = this.list[this.bottom];
    if (nextItem === undefined)
      return null;
    this.list[this.bottom] = undefined;
    this.bottom = (this.bottom + 1) & kMask;
    return nextItem;
  }
}

class FixedQueue {
  static #pool = [];

  constructor() {
    this.head = this.tail = FixedQueue.#pool.pop() ?? new FixedCircularBuffer();
  }

  isEmpty() {
    return this.head.isEmpty();
  }

  push(data) {
    if (this.head.isFull()) {
      // Head is full: Creates a new queue, sets the old queue's `.next` to it,
      // and sets it as the new main queue.
      this.head = this.head.next = FixedQueue.#pool.pop() ?? new FixedCircularBuffer();
    }
    this.head.push(data);
  }

  shift() {
    const tail = this.tail;
    const next = tail.shift();
    if (tail.isEmpty() && tail.next !== null) {
      // If there is another queue, it forms the new tail.
      this.tail = tail.next;
      tail.next = null;
      tail.bottom = 0;
      tail.top = 0;

      if (FixedQueue.#pool.length < 4) {
        FixedQueue.#pool.push(tail); // Recycle old tail
      }
    }
    return next;
  }

  unshift(data) {
    if (this.tail.isFull()) {
      const block = FixedQueue.#pool.pop() ?? new FixedCircularBuffer();
      block.next = this.tail;
      this.tail = block;
    }
    this.tail.unshift(data);
  }
};

Object.defineProperty(globalThis, "__nodeFixedQueue", {value: FixedQueue});
let queue;
let scheduled = false;
function nextTick(callback) {
  if (typeof callback !== 'function') {
    throw Object.assign(new TypeError('Expected a callback'), {code:'ERR_INVALID_ARG_TYPE'});
  }
  if (process._exiting)
    return;

  let args;
  switch (arguments.length) {
    case 1: break;
    case 2: args = [arguments[1]]; break;
    case 3: args = [arguments[1], arguments[2]]; break;
    case 4: args = [arguments[1], arguments[2], arguments[3]]; break;
    default:
      args = new Array(arguments.length - 1);
      for (let i = 1; i < arguments.length; i++)
        args[i - 1] = arguments[i];
  }
  queue ??= new FixedQueue();
  queue.push({callback, args, context:frame()});
  if (!scheduled) {
    scheduled = true;
    scheduleTicks();
  }
}
process.nextTick = nextTick;
return function processTicks() {
  let tock;
  while ((tock = queue.shift()) !== null) {
    const prior=frame(tock.context);
    try {
      const callback = tock.callback;
      if (tock.args === undefined) callback();
      else Reflect.apply(callback,undefined,tock.args);
    } finally { frame(prior); }
  }
  scheduled = false;
};
})
