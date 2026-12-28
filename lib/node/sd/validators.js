const kEmptyObject = Object.freeze(Object.create(null));
const kResistStopPropagation = Symbol.for("nodejs.resistStopPropagation");
class ERR_INVALID_ARG_TYPE extends TypeError {
  constructor(name, expected) {
    super('Expected ' + name + ' to be ' + expected);
    this.code = 'ERR_INVALID_ARG_TYPE';
  }
}
class AbortError extends Error {
  constructor(message = 'The operation was aborted', options) {
    super(message, options);
    this.name = 'AbortError';
    this.code = 'ABORT_ERR';
  }
}
function validateObject(v, name) {
  if (!v || typeof v !== 'object' || Array.isArray(v)) throw new ERR_INVALID_ARG_TYPE(name, 'object');
}
function validateBoolean(v, name) {
  if (typeof v !== 'boolean') throw new ERR_INVALID_ARG_TYPE(name, 'boolean');
}
function validateFunction(v, name) {
  if (typeof v !== 'function') throw new ERR_INVALID_ARG_TYPE(name, 'function');
}
function validateNumber(v, name, min) {
  if (typeof v !== 'number') throw new ERR_INVALID_ARG_TYPE(name, 'number');
  if (min !== undefined && !(v >= min)) throw Object.assign(new RangeError(name), {code:'ERR_OUT_OF_RANGE'});
}
function validateInteger(v, name, min) {
  validateNumber(v, name, min);
  if (!Number.isSafeInteger(v)) throw Object.assign(new RangeError(name), {code:'ERR_OUT_OF_RANGE'});
}
// Node.js internal/timers.getTimerDuration
export function getTimerDuration(ms, name = "msecs") {
  validateNumber(ms,name,0);
  if (!Number.isFinite(ms))
    throw Object.assign(new RangeError(name),{code:"ERR_OUT_OF_RANGE"});
  return ms > 0 ? Math.max(1,Math.min(Math.trunc(ms),2147483647)) : 0;
}
function validateAbortSignal(v, name) {
  if (v !== undefined && (typeof v?.aborted !== 'boolean' ||
      typeof v.addEventListener !== 'function' || typeof v.removeEventListener !== 'function'))
    throw new ERR_INVALID_ARG_TYPE(name, 'AbortSignal');
}
export {kEmptyObject,kResistStopPropagation,ERR_INVALID_ARG_TYPE,AbortError,validateObject,
        validateBoolean,validateFunction,validateNumber,validateInteger,validateAbortSignal};
