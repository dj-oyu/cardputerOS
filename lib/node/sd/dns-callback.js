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

// Adapted from Node.js v26.15.1 lib/dns.js.
import promises, {lookupOptions,resolveLookup} from "node:dns/promises";
import {validateFunction} from "./validators.js";
import {customPromisifyArgs} from "./callbacks.js";

export {promises};
export const {getServers,getDefaultResultOrder,setDefaultResultOrder,NOTFOUND} = promises;
export function lookup(hostname,options,callback) {
    if (typeof options === "function") {
        callback = options;
        options = undefined;
    }
    validateFunction(callback,"callback");
    const {family,all,literal} = lookupOptions(hostname,options);
    function complete({address,family}) {
        if (all) process.nextTick(callback,null,[{address,family}]);
        else process.nextTick(callback,null,address,family);
    }
    if (literal) complete({address:hostname,family:literal});
    else resolveLookup(hostname,family).then(complete,err=>process.nextTick(callback,err));
    return {};
}
Object.defineProperty(lookup,customPromisifyArgs,{value:["address","family"]});
export default {lookup,promises,getServers,getDefaultResultOrder,setDefaultResultOrder,NOTFOUND};
