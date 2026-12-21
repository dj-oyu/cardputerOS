interface NodeConsole {
    log(...args: unknown[]): void;
    info(...args: unknown[]): void;
    warn(...args: unknown[]): void;
    error(...args: unknown[]): void;
}
declare const console: NodeConsole;
declare const process: {
    argv: string[];
    platform: "cardputeros";
    arch: "arm64";
    cwd(): string;
    exitCode: number;
};
declare function queueMicrotask(fn: () => void): void;
declare function setTimeout<T extends any[]>(fn: (...args: T) => void, ms?: number, ...args: T): number;
declare function setInterval<T extends any[]>(fn: (...args: T) => void, ms?: number, ...args: T): number;
declare function clearTimeout(id: number): void;
declare function clearInterval(id: number): void;
declare module "node:timers/promises" {
    export function setTimeout<T = void>(ms?: number, value?: T): Promise<T>;
}
declare module "node:dns/promises" {
    export function lookup(host: string, options?: 4 | {family?: 4}): Promise<{address: string, family: 4}>;
    const dns: {lookup: typeof lookup};
    export default dns;
}
declare module "node:net" {
    type Options = {port: number, host?: string};
    interface Events {
        on(event: string, fn: (...args: any[]) => void): this;
        once(event: string, fn: (...args: any[]) => void): this;
        off(event: string, fn: (...args: any[]) => void): this;
    }
    interface Socket extends Events {
        connecting: boolean;
        destroyed: boolean;
        writableLength: number;
        pause(): this;
        resume(): this;
        setEncoding(name: "utf8" | "utf-8"): this;
        write(data: string | Uint8Array, callback?: () => void): boolean;
        end(data?: string | Uint8Array, callback?: () => void): this;
        destroy(): this;
    }
    interface Server extends Events {
        listen(port: number | Options, callback?: () => void): this;
        listen(port: number, host: string, callback?: () => void): this;
        address(): {port: number, address: string, family: "IPv4"} | null;
        close(callback?: () => void): this;
    }
    export function createServer(listener?: (socket: Socket) => void): Server;
    export function connect(port: number | Options, listener?: () => void): Socket;
    export function connect(port: number, host: string, listener?: () => void): Socket;
    export const createConnection: typeof connect;
    const net: {createServer: typeof createServer, connect: typeof connect, createConnection: typeof connect};
    export default net;
}
declare module "node:tls" {
    import type {Server, Socket} from "node:net";
    export interface Options {
        ca?: string;
        key?: string;
        cert?: string;
        servername?: string;
        handshakeTimeout?: number;
    }
    export interface TLSSocket extends Socket {
        readonly encrypted: true;
        readonly authorized: boolean;
    }
    export function createServer(options: Options, listener?: (socket: TLSSocket) => void): Server;
    export function connect(options: Options & {host?: string, port: number}, listener?: () => void): TLSSocket;
    export function connect(port: number, host: string, listener?: () => void): TLSSocket;
    const tls: {connect: typeof connect, createServer: typeof createServer};
    export default tls;
}
declare module "node:http" {
    import type {Server, Socket} from "node:net";
    type Headers = Record<string, string | number>;
    export interface Options {
        hostname?: string; host?: string; port?: number; path?: string;
        method?: string; headers?: Headers;
    }
    export interface IncomingMessage {
        socket: Socket;
        method?: string;
        url?: string;
        statusCode?: number;
        headers: Record<string, string>;
        complete: boolean;
        on(name: string, callback: (...args: any[]) => void): this;
        setEncoding(encoding: "utf8" | "utf-8"): this;
        pause(): this;
        resume(): this;
    }
    export interface ClientRequest {
        socket: Socket;
        on(name: string, callback: (...args: any[]) => void): this;
        setHeader(name: string, value: string | number): this;
        getHeader(name: string): string | undefined;
        write(chunk: string | Uint8Array): boolean;
        end(chunk?: string | Uint8Array): this;
        destroy(): void;
    }
    export interface ServerResponse extends ClientRequest {
        statusCode: number;
        writeHead(status: number, headers?: Headers): this;
    }
    export type Handler = (request: IncomingMessage, response: ServerResponse) => void;
    export interface RequestFn<T> {
        (target: string | T, listener?: (message: IncomingMessage) => void): ClientRequest;
        (url: string, options: T, listener?: (message: IncomingMessage) => void): ClientRequest;
    }
    export const request: RequestFn<Options>;
    export const get: typeof request;
    export function createServer(handler?: Handler): Server;
    const http: {request: typeof request, get: typeof get, createServer: typeof createServer};
    export default http;
}
declare module "node:https" {
    import type {Server} from "node:net";
    import type {Options as TLSOptions} from "node:tls";
    import type {Options, RequestFn, Handler} from "node:http";
    export const request: RequestFn<Options & TLSOptions>;
    export const get: typeof request;
    export function createServer(options: TLSOptions, handler?: Handler): Server;
    const https: {request: typeof request, get: typeof get, createServer: typeof createServer};
    export default https;
}
declare module "node:fs/promises" {
    type Encoding = "utf8" | "utf-8";
    type Data = string | Uint8Array | ArrayBuffer;
    type TextOptions = Encoding | {encoding: Encoding};
    export function readFile(path: string): Promise<Uint8Array>;
    export function readFile(path: string, options: TextOptions): Promise<string>;
    export function writeFile(path: string, data: Data | FetchBody, options?: TextOptions): Promise<void>;
    export function appendFile(path: string, data: Data, options?: TextOptions): Promise<void>;
    export function mkdir(path: string, options?: {recursive?: boolean}): Promise<void>;
    export function readdir(path: string): Promise<string[]>;
    export interface Stats {
        size: number;
        mtime: Date;
        mtimeMs: number;
        isDirectory(): boolean;
        isFile(): boolean;
    }
    export function stat(path: string): Promise<Stats>;
    export function unlink(path: string): Promise<void>;
    export function rm(path: string, options?: {force?: boolean}): Promise<void>;
    export function rmdir(path: string): Promise<void>;
    export function rename(from: string, to: string): Promise<void>;
    export function access(path: string, mode?: 0): Promise<void>;
    const fs: {readFile: typeof readFile, writeFile: typeof writeFile, appendFile: typeof appendFile,
        mkdir: typeof mkdir, readdir: typeof readdir, stat: typeof stat, unlink: typeof unlink,
        rm: typeof rm, rmdir: typeof rmdir, rename: typeof rename, access: typeof access};
    export default fs;
}
declare module "node:fs" {
    import promises from "node:fs/promises";
    export {promises};
    const fs: {promises: typeof promises};
    export default fs;
}
declare class AbortSignal {
    readonly aborted: boolean;
    readonly reason: any;
    static timeout(ms: number): AbortSignal;
    throwIfAborted(): void;
    addEventListener(type: "abort", fn: () => void): void;
    removeEventListener(type: "abort", fn: () => void): void;
}
declare class AbortController {
    readonly signal: AbortSignal;
    abort(reason?: any): void;
}
type HeadersInit = Headers | Record<string, string> | [string,string][];
declare class Headers {
    constructor(init?: HeadersInit);
    set(key: string, value: string): void;
    append(key: string, value: string): void;
    get(key: string): string | null;
    has(key: string): boolean;
    delete(key: string): void;
    forEach(fn: (value: string, key: string, headers: Headers) => void): void;
}
type BodyInit = string | Uint8Array | ArrayBuffer;
interface RequestInit {
    method?: string;
    headers?: HeadersInit;
    body?: BodyInit;
    signal?: AbortSignal;
    redirect?: "follow" | "manual" | "error";
}
declare class Request {
    constructor(input: string | Request, init?: RequestInit);
    readonly method: string;
    readonly url: string;
    readonly headers: Headers;
    readonly signal: AbortSignal;
    readonly redirect: string;
}
interface FetchBody extends AsyncIterable<Uint8Array> {
    readonly locked: boolean;
    cancel(reason?: any): Promise<void>;
    getReader(): {
        read(): Promise<{done: false, value: Uint8Array} | {done: true, value?: undefined}>;
        releaseLock(): void;
        cancel(reason?: any): Promise<void>;
    };
}
declare class Response {
    readonly body: FetchBody;
    constructor(body?: BodyInit, init?: {status?: number, statusText?: string, headers?: HeadersInit});
    readonly status: number;
    readonly statusText: string;
    readonly ok: boolean;
    readonly url: string;
    readonly redirected: boolean;
    readonly headers: Headers;
    readonly bodyUsed: boolean;
    arrayBuffer(): Promise<ArrayBuffer>;
    text(): Promise<string>;
    json(): Promise<any>;
}
declare function fetch(input: string | Request, init?: RequestInit): Promise<Response>;
