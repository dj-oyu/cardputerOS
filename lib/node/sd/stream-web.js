// web-streams-polyfill 3.3.3 ponyfill.es2018.mjs, SHA-256
// 290a11115a4d89533d84841c0c0188ef683069696c2480143b60416a9d93e3bb.
// Leave the upstream module intact. Expose stream state to node:stream
// without acquiring a reader, draining data or installing listeners.
import * as streams from "./web-streams-polyfill.js";
import * as codecs from "./web-codecs.js";
export * from "./web-codecs.js";
export * from "./web-streams-polyfill.js";
const readable=streams.ReadableStream.prototype;
const writable=streams.WritableStream.prototype;
// Like Node's kIsClosedPromise, observe the stream independently of its
// current reader/writer. The ponyfill only exposes closed on those locks.
// Intercept the instance's state transitions while there are observers,
// restoring the data property on completion or last unsubscribe.
const observers=new WeakMap();
const observe=Symbol.for("nodejs.stream.observeClose");
const fail=Symbol.for("nodejs.stream.controllerError");
function observeClose(notify) {
    const stream=this;
    let state=stream._state;
    if (state==="closed" || state==="errored") {
        notify();
        return;
    }
    let listeners=observers.get(stream);
    if (!listeners) {
        listeners=new Set();
        Object.defineProperty(stream,"_state",{
            configurable:true,enumerable:true,
            get(){return state;},
            set(next){
                state=next;
                if (next!=="closed" && next!=="errored") return;
                restore(stream,next);
                // ReadableStreamError sets _storedError after _state.
                for (const listener of listeners) listener();
                listeners.clear();
            }
        });
        observers.set(stream,listeners);
    }
    listeners.add(notify);
    return ()=>{
        if (listeners.delete(notify) && !listeners.size) restore(stream,stream._state);
    };
}
function restore(stream,state) {
    observers.delete(stream);
    Object.defineProperty(stream,"_state",{value:state,writable:true,configurable:true,enumerable:true});
}
Object.defineProperties(readable,{
    [fail]:{value(error){this._readableStreamController.error(error);}},
    [observe]:{value:observeClose},
    [Symbol.for("nodejs.stream.readable")]:{get(){return this._state==="readable";}},
    [Symbol.for("nodejs.stream.disturbed")]:{get(){return this._disturbed;}},
    [Symbol.for("nodejs.stream.errored")]:{get(){return this._state==="errored";}}
});
Object.defineProperties(writable,{
    [fail]:{value(error){this._writableStreamController.error(error);}},
    [observe]:{value:observeClose},
    [Symbol.for("nodejs.stream.writable")]:{get(){return this._state==="writable";}},
    [Symbol.for("nodejs.stream.errored")]:{get(){return this._state==="errored";}}
});
export default Object.freeze({...streams,...codecs});
