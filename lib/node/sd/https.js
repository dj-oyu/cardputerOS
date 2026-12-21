import tls from "node:tls";
import {serve, send} from "node:http";
export const createServer = (options, handler) => serve(tls, options, handler);
export const request = (...args) => send(tls, ...args);
export const get = (...args) => request(...args).end();
export default {createServer, request, get};
