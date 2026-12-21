import {lookupIPv4} from "node:net";

export async function lookup(host, options = {}) {
    const family = typeof options === "number" ? options : options.family;
    if ((family && family !== 4) || options.all) throw new TypeError("Single IPv4 lookup only");
    return lookupIPv4(host);
}
export default {lookup};
