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

// Adapted from Node.js v26.15.1 lib/dns and internal/dns/promises.
// lwIP returns one address and exposes no per-query getaddrinfo hints.
import {isIP,lookupIPv4,dnsServers as getServers} from "node:net";
import {validateBoolean,validateNumber,ERR_INVALID_ARG_TYPE} from "./validators.js";

const validDnsOrders = ["verbatim","ipv4first","ipv6first"];
let defaultOrder = "verbatim";
export const NOTFOUND = "ENOTFOUND";
export {getServers};
export function getDefaultResultOrder() { return defaultOrder; }
export function setDefaultResultOrder(order) {
    if (!validDnsOrders.includes(order)) invalid("dnsOrder");
    defaultOrder = order;
}
function invalid(name) {
    throw Object.assign(new TypeError("Invalid " + name),{code:"ERR_INVALID_ARG_VALUE"});
}
export function lookupOptions(hostname,options) {
    if (!hostname) invalid("hostname");
    if (typeof hostname !== "string") throw new ERR_INVALID_ARG_TYPE("hostname","string");
    if (hostname.includes("\0")) invalid("hostname");
    let family = 0, all = false;
    if (typeof options === "number") {
        family = options;
    } else if (options !== undefined && typeof options !== "object") {
        throw new ERR_INVALID_ARG_TYPE("options",["integer","object"]);
    } else {
        if (options?.hints != null) {
            validateNumber(options.hints,"options.hints");
            if (options.hints !== 0) invalid("options.hints");
        }
        if (options?.family != null) {
            switch (options.family) {
                case "IPv4": family = 4; break;
                case "IPv6": family = 6; break;
                default: family = options.family;
            }
        }
        if (options?.all != null) {
            validateBoolean(options.all,"options.all");
            all = options.all;
        }
        if (options?.verbatim != null) validateBoolean(options.verbatim,"options.verbatim");
        if (options?.order != null && !validDnsOrders.includes(options.order)) invalid("options.order");
    }
    if (![0,4,6].includes(family)) invalid("family");
    return {family,all,literal:isIP(hostname)};
}

export function resolveLookup(hostname,family) {
    if (family===6) return Promise.reject(Object.assign(
        new Error("IPv6 name resolution is unavailable"),
        {code:"EAFNOSUPPORT",syscall:"getaddrinfo",hostname}));
    return lookupIPv4(hostname).catch(err=>{
        const code = err.code==="EBUSY" || err.code==="ETIMEDOUT" ? "EAI_AGAIN" : err.code;
        throw Object.assign(err,{code,hostname,syscall:"getaddrinfo",
            message:"getaddrinfo "+code+" "+hostname});
    });
}

export function lookup(hostname,options) {
    const {family,all,literal} = lookupOptions(hostname,options);
    if (literal) {
        const result = {address:hostname,family:literal};
        return Promise.resolve(all ? [result] : result);
    }
    const pending = resolveLookup(hostname,family);
    return all ? pending.then(result=>[result]) : pending;
}
export default {lookup,getServers,getDefaultResultOrder,setDefaultResultOrder,NOTFOUND};
