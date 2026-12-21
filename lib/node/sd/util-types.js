// Object brands come directly from the QuickJS class of the value.
const types = import.meta.types;
export const {
    isArgumentsObject, isArrayBuffer, isAsyncFunction, isBigIntObject,
    isBooleanObject, isDate, isGeneratorFunction, isGeneratorObject,
    isMap, isMapIterator, isModuleNamespaceObject, isNativeError,
    isNumberObject, isPromise, isProxy, isRegExp,
    isSet, isSetIterator, isSharedArrayBuffer, isStringObject,
    isSymbolObject, isWeakMap, isWeakSet, isAnyArrayBuffer,
    isBoxedPrimitive, isArrayBufferView, isDataView, isTypedArray,
    isUint8Array, isUint8ClampedArray, isUint16Array, isUint32Array,
    isInt8Array, isInt16Array, isInt32Array, isFloat16Array,
    isFloat32Array, isFloat64Array, isBigInt64Array, isBigUint64Array,
} = types;

// This runtime exposes no V8 External, KeyObject or CryptoKey instances.
export function isExternal(value) { return false; }
export function isKeyObject(value) { return false; }
export function isCryptoKey(value) { return false; }
export default Object.assign(types,{isExternal,isKeyObject,isCryptoKey});
