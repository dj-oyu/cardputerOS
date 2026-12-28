import * as tls from "node:tls";
import {Agent as HttpAgent, serve, send} from "node:http";
import {createHash} from "node:crypto";

// Node.js lib/https Agent.getName, limited to supported TLS options.
// Encode tuple boundaries and keep PEM data out of the public socket table.
export class Agent extends HttpAgent {
    protocol = "https:";
    defaultPort = 443;
    getName(options = {}) {
        const host = options.host ?? "localhost";
        const ca = options.ca ?? this.options.ca;
        return JSON.stringify([super.getName(options),host,options.port,
            options.servername ?? this.options.servername ?? host,
            ca === undefined ? null : createHash("sha256").update(ca).digest("hex")]);
    }
}
export const globalAgent = new Agent({keepAlive:true,timeout:5000});
export const createServer = (options, handler) => serve(tls, options, handler);
export const request = (...args) => send(tls, globalAgent, ...args);
export const get = (...args) => request(...args).end();
export default {Agent, globalAgent, createServer, request, get};
