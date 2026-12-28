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


// Adapted from Node.js internal/streams/readable (howMuchToRead, fromList,
// computeNewHighWaterMark). Allocate only for read() or 'readable' consumers.
const FixedQueue = globalThis.__nodeFixedQueue;
const emptyValue = Symbol("undefined chunk");

function computeNewHighWaterMark(n) {
    if (n>0x40000000)
        throw Object.assign(new RangeError("size exceeds 1 GiB"),{code:"ERR_OUT_OF_RANGE"});
    n--;
    n |= n >>> 1;
    n |= n >>> 2;
    n |= n >>> 4;
    n |= n >>> 8;
    n |= n >>> 16;
    return n+1;
}

export class ReadableBuffer {
    length=0;
    eof=false;
    #head;
    #rest;
    #reading=false;
    #scheduled=false;
    #notify=false;
    #more;
    #wake;
    #wanted=0;
    constructor(stream,iterator,convert,end,flush,pending=false) {
        this.#reading=pending;
        this.stream=stream;
        this.iterator=iterator;
        this.convert=convert;
        this.end=end;
        this.flush=flush;
    }
    // Node's setEncoding consumes only unread chunks. Keep any unfinished
    // sequence in the decoder, including across a pending asynchronous read.
    setEncoding(decoder) {
        let content="";
        while (this.length) {
            const n=this.stream.readableObjectMode ? 1 : this.#head.length;
            content+=decoder.write(this.#take(n));
        }
        if (this.eof) content+=decoder.end();
        if (content) {
            this.#head=content;
            this.length=this.stream.readableObjectMode ? 1 : content.length;
        }
        if (!this.eof && !this.#reading && (this.#wanted>this.length ||
            (!this.length && this.stream.listenerCount("readable")))) this.#requestMore();
    }
    #next() {
        this.#head=this.#rest?.shift();
    }
    #take(n) {
        const first=this.#head;
        if (this.stream.readableObjectMode || n===first.length) {
            this.#next();
            this.length-=n;
            return first===emptyValue ? undefined : first;
        }
        if (n<first.length) {
            this.#head=first.slice(n);
            this.length-=n;
            return first.slice(0,n);
        }
        const text=typeof first==="string" || !!this.stream.readableEncoding;
        let result=text ? "" : Buffer.allocUnsafe(n);
        for (let offset=0;offset<n;) {
            const value=this.#head, count=Math.min(value.length,n-offset);
            if (text) result+=value.slice(0,count);
            else value.copy(result,offset,0,count);
            if (count===value.length) this.#next();
            else this.#head=value.slice(count);
            offset+=count;
        }
        this.length-=n;
        return result;
    }
    push(value,front=false) {
        const stream=this.stream;
        // Replaying bytes does not complete a pending iterator.next() or _read.
        if (!front) this.#reading=false;
        if (stream.destroyed) return false;
        if (value===null) this.eof=true;
        else {
            const n=stream.readableObjectMode ? 1 : value?.length;
            if (!n) {
                this.#requestMore();
                return this.length<stream.readableHighWaterMark;
            }
            if (value===undefined) value=emptyValue;
            if (!this.length) this.#head=value;
            else if (front) {
                (this.#rest ??= new FixedQueue()).unshift(this.#head);
                this.#head=value;
            } else (this.#rest ??= new FixedQueue()).push(value);
            this.length+=n;
        }
        this.#wake?.();
        this.#wake=undefined;
        if (this.eof || this.length>=this.#wanted) this.#schedule(true);
        else this.#requestMore();
        return !this.eof && this.length<stream.readableHighWaterMark;
    }
    #requestMore() {
        if (this.#more || this.eof || this.stream.destroyed) return;
        this.#more=setImmediate(()=>{
            this.#more=undefined;
            if (this.length<this.#wanted || !this.length) this.#request();
        });
    }
    #schedule(notify) {
        this.#notify ||= notify;
        if (this.#scheduled) return;
        this.#scheduled=true;
        process.nextTick(()=>{
            this.#scheduled=false;
            const notify=this.#notify;
            this.#notify=false;
            const s=this.stream;
            if (s.destroyed || s.readableEnded) return;
            if (notify && (this.length || this.eof)) s.emit("readable");
            if (this.eof && !this.length && !s.destroyed) this.end();
        });
    }
    listen() {
        if (this.length || this.eof) this.#schedule(true);
        else process.nextTick(()=>{ if (!this.length && this.stream.listenerCount("readable")) this.#request(); });
    }
    #accept({done,value}) {
        if (this.stream.destroyed) return;
        if (done) {
            const tail=this.flush?.();
            if (tail) this.push(tail);
            this.push(null);
        }
        else if (value?.then && !this.iterator[Symbol.asyncIterator])
            Promise.resolve(value).then(v=>this.push(this.convert(v))).catch(e=>this.stream.destroy(e));
        else this.push(this.convert(value));
    }
    #request() {
        if (this.#reading || this.eof || this.stream.destroyed) return;
        this.#reading=true;
        try {
            if (!this.iterator) this.stream._read(this.stream.readableHighWaterMark);
            else {
                const item=this.iterator.next();
                if (item?.then) item.then(result=>this.#accept(result)).catch(e=>this.stream.destroy(e));
                else this.#accept(item);
            }
        } catch (e) { this.stream.destroy(e); }
    }
    read(size) {
        const s=this.stream;
        if (s.destroyed || s.readableEnded) return null;
        if (!Number.isInteger(size)) size=Number.parseInt(size,10);
        if (size>s.readableHighWaterMark) s.readableHighWaterMark=computeNewHighWaterMark(size);
        if (size<=0) {
            if (!this.length) this.#request();
            return null;
        }
        const single=s.readableObjectMode || Number.isNaN(size);
        this.#wanted=single ? 1 : size;
        if (this.length<this.#wanted) this.#request();
        if (!this.length || (!this.eof && this.length<this.#wanted)) return null;
        const n=s.readableObjectMode ? 1 : single && typeof this.#head!=="string"
            ? this.#head.length : Math.min(this.length, single ? this.length : size);
        const result=this.#take(n);
        this.#wanted=0;
        if (!this.length) {
            if (this.eof) this.#schedule(false);
            else if (s.listenerCount("readable")) this.#requestMore();
        }
        return result;
    }
    async *chunks() {
        while (!this.stream.destroyed) {
            const value=this.read();
            if (value!==null) yield value;
            else if (this.eof) return;
            else if (!this.stream.destroyed) await new Promise(resolve=>{this.#wake=resolve;});
        }
        if (this.stream.errored) throw this.stream.errored;
    }
    close() {
        if (this.#more) clearImmediate(this.#more);
        this.#wake?.();
        this.#wake=this.#rest=this.#head=undefined;
        this.length=0;
        if (!this.eof && this.iterator?.return) {
            try { Promise.resolve(this.iterator.return()).catch(()=>{}); } catch {}
        }
    }
}
