import assert, {AssertionError, Assert, strict} from "node:assert";
import check, {deepEqual} from "assert/strict";
import {createRequire} from "node:module";
import util, {types,isDeepStrictEqual} from "node:util";
import predicates, {isProxy} from "util/types";
import * as namespace from "node:util/types";
const req = createRequire("/sd/scripts/assert.mjs");
check.equal(req("util/types"),types);
check.equal(util.types,predicates);
check.equal(req("util").isDeepStrictEqual,isDeepStrictEqual);
check(types.isModuleNamespaceObject(namespace));
check.equal(Object.keys(types).length,43);
for (const [name,test] of Object.entries(types)) {
    check.equal(namespace[name],test);
    check.equal(test(),false);
}
for (const ctor of [Uint8Array,Uint8ClampedArray,Int8Array,Uint16Array,Int16Array,
                    Uint32Array,Int32Array,BigInt64Array,BigUint64Array,Float32Array,Float64Array]) {
    const v = new ctor(1);
    check(types["is"+ctor.name](v) && types.isTypedArray(v) && types.isArrayBufferView(v));
    check(types.isArrayBuffer(v.buffer) && types.isAnyArrayBuffer(v.buffer));
}
check(types.isNativeError(new TypeError()) && !types.isNativeError(Object.create(Error.prototype)));
check(types.isRegExp(/./) && types.isPromise(Promise.resolve()));
check(types.isWeakMap(new WeakMap()) && types.isWeakSet(new WeakSet()));
check(types.isMap(new Map()) && types.isSet(new Set()));
check(types.isBigIntObject(Object(1n)) && types.isSymbolObject(Object(Symbol())));
check(types.isBooleanObject(Object(false)) && types.isStringObject(Object("a")) && types.isNumberObject(Object(0)));
check(types.isArgumentsObject((function(){return arguments;})()));
const generator = async function*(){};
check(types.isAsyncFunction(generator) && types.isGeneratorFunction(generator) &&
      types.isGeneratorObject(generator()));
check(types.isMapIterator(new Map().entries()) && types.isSetIterator(new Set().values()));
for (const v of [Symbol(),1n,false,1,"text"]) {
    check(!types.isBoxedPrimitive(v));
    check(types.isBoxedPrimitive(Object(v)));
}
check(!types.isDate(Object.create(Date.prototype)));
check(types.isDate(Object.setPrototypeOf(new Date(),null)));
check(!types.isMap({[Symbol.toStringTag]:"Map"}));
const proxy = new Proxy(new Map(),{get(){throw Error("trap")},getPrototypeOf(){throw Error("proto")}});
check(isProxy(proxy) && !types.isMap(proxy) && !types.isPromise(proxy));
check(types.isArrayBufferView(new DataView(new ArrayBuffer(1))));
check(!types.isTypedArray(new DataView(new ArrayBuffer(1))));
check(types.isUint8Array(Buffer.alloc(1)) && !types.isUint8ClampedArray(Buffer.alloc(1)));
check(!isDeepStrictEqual({},Object.create(null)));
check(isDeepStrictEqual({},Object.create(null),true));
if (assert !== req("assert") || check !== strict || req("node:assert/strict") !== strict)
    throw Error("assert module identity");
function mustFail(fn, operator) {
    try { fn(); } catch (err) {
        if (err instanceof AssertionError && err.code === "ERR_ASSERTION" &&
            err.operator === operator) return;
        throw err;
    }
    throw Error("expected assertion failure " + operator);
}
assert.equal(1,"1");
mustFail(()=>check.equal(1,"1"),"strictEqual");
mustFail(()=>deepEqual({a:1},{a:"1"}),"deepStrictEqual");
assert.deepEqual([1],["1"]);
check.equal(NaN,NaN);
check.notEqual(-0,0);
const a = {}, b = {};
a.self = a; b.self = b;
check(isDeepStrictEqual(a,b));
check.deepEqual(a,b);
check.deepEqual(new Map([[{x:1}, new Set([a,2])]]),new Map([[{x:1},new Set([2,b])]]));
check.notDeepEqual([,1],[undefined,1]);
check.notDeepEqual(/a/i,/a/);
check.partialDeepStrictEqual({a:[1,2,3],b:0},{a:[1,3]});
new Assert({skipPrototype:true}).deepEqual(Object.create(null),{});
check.throws(()=>{throw new RangeError("bad")},{name:"RangeError",message:/bad/});
check.throws(()=>check(false,"oops"),{code:"ERR_ASSERTION",actual:false,expected:true});
check.doesNotThrow(()=>check.match("xyz",/y/));
await check.rejects(async()=>{throw new TypeError("bad")},TypeError);
await check.doesNotReject(Promise.resolve());
check.deepEqual(new DataView(new ArrayBuffer(3)),new DataView(new ArrayBuffer(3)));
check.notDeepEqual(new Uint16Array([1]),new Uint16Array([257]));
const x = Buffer.alloc(512*1024), y = Buffer.alloc(x.length+1).subarray(1);
check.deepEqual(x,y);
const tag = Symbol();
x[tag]=1;
check.notDeepEqual(x,y);
y[tag]=1;
x.info="extra";
check.notDeepEqual(x,y);
y.info="extra";
check.deepEqual(x,y);
x[x.length-1]=128;
check(!isDeepStrictEqual(x,y));
check.notDeepEqual(x,y);
check.equal(Buffer.compare(x,y),1);
check.equal(Buffer.compare(y,x),-1);
check.equal(Buffer.compare(Buffer.alloc(0),Buffer.alloc(0)),0);
console.log("assert-ok");
