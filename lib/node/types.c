#ifdef CZ_NODE
#include "io.h"
#include "node_classes.h"

/* The generated class enum belongs to the exact engine being linked.
 * Never consult a user getter, @@toStringTag or a Proxy trap here. */
enum { ANY_BUFFER = JS_CLASS_INIT_COUNT, BOXED, VIEW, TYPED };

static JSValue predicate(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args, int kind)
{
    (void)self;
    JSClassID id = argc ? JS_GetClassID(args[0]) : JS_INVALID_CLASS_ID;
    bool match = id == (JSClassID)kind;
    switch (kind) {
    case JS_CLASS_ARGUMENTS: match |= id == JS_CLASS_MAPPED_ARGUMENTS; break;
    case JS_CLASS_ASYNC_FUNCTION:
    case JS_CLASS_GENERATOR_FUNCTION: match |= id == JS_CLASS_ASYNC_GENERATOR_FUNCTION; break;
    case JS_CLASS_GENERATOR: match |= id == JS_CLASS_ASYNC_GENERATOR; break;
    case ANY_BUFFER: match = id == JS_CLASS_ARRAY_BUFFER || id == JS_CLASS_SHARED_ARRAY_BUFFER; break;
    case BOXED: match = (id >= JS_CLASS_NUMBER && id <= JS_CLASS_SYMBOL) || id == JS_CLASS_BIG_INT; break;
    case VIEW: match = id >= JS_CLASS_UINT8C_ARRAY && id <= JS_CLASS_DATAVIEW; break;
    case TYPED: match = id >= JS_CLASS_UINT8C_ARRAY && id <= JS_CLASS_FLOAT64_ARRAY; break;
    }
    return JS_NewBool(ctx, match);
}

JSValue node_util_types(JSContext *ctx)
{
    static const struct { const char *name; int kind; } types[] = {
        {"isArgumentsObject", JS_CLASS_ARGUMENTS},
        {"isArrayBuffer", JS_CLASS_ARRAY_BUFFER},
        {"isAsyncFunction", JS_CLASS_ASYNC_FUNCTION},
        {"isBigIntObject", JS_CLASS_BIG_INT},
        {"isBooleanObject", JS_CLASS_BOOLEAN},
        {"isDate", JS_CLASS_DATE},
        {"isGeneratorFunction", JS_CLASS_GENERATOR_FUNCTION},
        {"isGeneratorObject", JS_CLASS_GENERATOR},
        {"isMap", JS_CLASS_MAP},
        {"isMapIterator", JS_CLASS_MAP_ITERATOR},
        {"isModuleNamespaceObject", JS_CLASS_MODULE_NS},
        {"isNativeError", JS_CLASS_ERROR},
        {"isNumberObject", JS_CLASS_NUMBER},
        {"isPromise", JS_CLASS_PROMISE},
        {"isProxy", JS_CLASS_PROXY},
        {"isRegExp", JS_CLASS_REGEXP},
        {"isSet", JS_CLASS_SET},
        {"isSetIterator", JS_CLASS_SET_ITERATOR},
        {"isSharedArrayBuffer", JS_CLASS_SHARED_ARRAY_BUFFER},
        {"isStringObject", JS_CLASS_STRING},
        {"isSymbolObject", JS_CLASS_SYMBOL},
        {"isWeakMap", JS_CLASS_WEAKMAP},
        {"isWeakSet", JS_CLASS_WEAKSET},
        {"isAnyArrayBuffer", ANY_BUFFER},
        {"isBoxedPrimitive", BOXED},
        {"isArrayBufferView", VIEW},
        {"isDataView", JS_CLASS_DATAVIEW},
        {"isTypedArray", TYPED},
        {"isUint8Array", JS_CLASS_UINT8_ARRAY},
        {"isUint8ClampedArray", JS_CLASS_UINT8C_ARRAY},
        {"isUint16Array", JS_CLASS_UINT16_ARRAY},
        {"isUint32Array", JS_CLASS_UINT32_ARRAY},
        {"isInt8Array", JS_CLASS_INT8_ARRAY},
        {"isInt16Array", JS_CLASS_INT16_ARRAY},
        {"isInt32Array", JS_CLASS_INT32_ARRAY},
        {"isFloat16Array", JS_CLASS_FLOAT16_ARRAY},
        {"isFloat32Array", JS_CLASS_FLOAT32_ARRAY},
        {"isFloat64Array", JS_CLASS_FLOAT64_ARRAY},
        {"isBigInt64Array", JS_CLASS_BIG_INT64_ARRAY},
        {"isBigUint64Array", JS_CLASS_BIG_UINT64_ARRAY},
    };
    JSValue result = JS_NewObject(ctx);
    if (JS_IsException(result)) return result;
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++) {
        JSValue fn = JS_NewCFunctionMagic(ctx, predicate, types[i].name, 1,
                                          JS_CFUNC_generic_magic, types[i].kind);
        if (JS_IsException(fn) || JS_DefinePropertyValueStr(ctx, result, types[i].name, fn, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, result);
            return JS_EXCEPTION;
        }
    }
    return result;
}
#endif
