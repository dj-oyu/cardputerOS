interface ImportMeta {
    readonly filename: string;
    readonly url: string;
    readonly main: boolean;
}
declare module "node:module" {
    export interface Require {
        (id: string): any;
        resolve(id: string): string;
        cache: Record<string, Module>;
        readonly main: Module | undefined;
    }
    export function createRequire(filename: string | URL): Require;
    export function isBuiltin(id: string): boolean;
    export const builtinModules: readonly string[];
    export class Module {
        constructor(filename: string, parent?: Module | null);
        id: string;
        filename: string;
        path: string;
        loaded: boolean;
        children: Module[];
        parent: Module | null;
        require: Require;
        exports: any;
        static createRequire: typeof createRequire;
        static isBuiltin: typeof isBuiltin;
        static builtinModules: typeof builtinModules;
    }
    export default Module;
}
declare module "module" { export * from "node:module"; export {default} from "node:module"; }
interface NodeConsole {
    debug(...args:unknown[]):void;
    assert(value?:unknown,...args:unknown[]):void;
    clear():void;
    count(label?:string):void;
    countReset(label?:string):void;
    dir(value:unknown,options?:import("node:util").InspectOptions):void;
    dirxml(...args:unknown[]):void;
    group(...args:unknown[]):void;
    groupCollapsed(...args:unknown[]):void;
    groupEnd():void;
    table(data:unknown,properties?:readonly string[]):void;
    time(label?:string):void;
    timeEnd(label?:string):void;
    timeLog(label?:string,...args:unknown[]):void;
    trace(...args:unknown[]):void;
    log(...args: unknown[]): void;
    info(...args: unknown[]): void;
    warn(...args: unknown[]): void;
    error(...args: unknown[]): void;
}
declare const console: NodeConsole & {Console:typeof import("node:console").Console};
declare module "node:console" {
    export interface ConsoleOutput {write(data:string):unknown}
    export interface ConsoleOptions {
        stdout:ConsoleOutput;
        stderr?:ConsoleOutput;
        ignoreErrors?:boolean;
        colorMode?:boolean|"auto";
        groupIndentation?:number;
        inspectOptions?:import("node:util").InspectOptions|Map<ConsoleOutput,import("node:util").InspectOptions>;
    }
    export interface Console extends NodeConsole {}
    export const Console:{
        new(stdout:ConsoleOutput,stderr?:ConsoleOutput,ignoreErrors?:boolean):Console;
        new(options:ConsoleOptions):Console;
    };
    export const log:NodeConsole["log"],info:NodeConsole["info"],debug:NodeConsole["debug"],
        error:NodeConsole["error"],warn:NodeConsole["warn"],assert:NodeConsole["assert"],
        dir:NodeConsole["dir"],dirxml:NodeConsole["dirxml"],clear:NodeConsole["clear"],
        time:NodeConsole["time"],timeLog:NodeConsole["timeLog"],timeEnd:NodeConsole["timeEnd"],
        count:NodeConsole["count"],countReset:NodeConsole["countReset"],trace:NodeConsole["trace"],
        group:NodeConsole["group"],groupCollapsed:NodeConsole["groupCollapsed"],
        groupEnd:NodeConsole["groupEnd"],table:NodeConsole["table"];
    export default console;
}
declare module "console" {export * from "node:console";export {default} from "node:console";}
declare const process: import("node:events").EventEmitter & {
    getBuiltinModule<K extends keyof NodeJS.BuiltinModuleMap>(id: K | `node:${K}`): NodeJS.BuiltinModuleMap[K];
    getBuiltinModule(id: string): unknown;
    readonly stdin: import("node:readline").Input & {isPaused():boolean;readonly readableEnded:boolean};
    readonly stdout: import("node:readline").Output & import("node:events").EventEmitter;
    readonly stderr: import("node:readline").Output & import("node:events").EventEmitter;
    exit(code?:number):never;
    argv: string[];
    platform: "cardputeros";
    arch: "arm64";
    env: Record<string, string | undefined>;
    hrtime: { (previous?: [number,number]): [number,number]; bigint(): bigint };
    memoryUsage: { (): NodeJS.MemoryUsage; rss(): number };
    uptime(): number;
    nextTick(fn: (...args: any[]) => void, ...args: any[]): void;
    cwd(): string;
    exitCode: number;
};
declare function queueMicrotask(fn: () => void): void;
declare namespace NodeJS {
    interface BuiltinModuleMap {
        "test": typeof import("node:test").default;
        "assert": typeof import("node:assert").default;
        "assert/strict": typeof import("node:assert/strict").default;
        "async_hooks": typeof import("node:async_hooks").default;
        "buffer": typeof import("node:buffer").default;
        "console": typeof import("node:console").default;
        "crypto": typeof import("node:crypto").default;
        "dgram": typeof import("node:dgram").default;
        "diagnostics_channel": typeof import("node:diagnostics_channel").default;
        "dns": typeof import("node:dns").default;
        "dns/promises": typeof import("node:dns/promises").default;
        "events": typeof import("node:events").default;
        "fs": typeof import("node:fs").default;
        "fs/promises": typeof import("node:fs/promises").default;
        "http": typeof import("node:http").default;
        "https": typeof import("node:https").default;
        "module": typeof import("node:module").default;
        "net": typeof import("node:net").default;
        "os": typeof import("node:os").default;
        "path": typeof import("node:path").default;
        "path/posix": typeof import("node:path/posix").default;
        "perf_hooks": typeof import("node:perf_hooks").default;
        "process": typeof import("node:process").default;
        "querystring": typeof import("node:querystring").default;
        "readline": typeof import("node:readline").default;
        "readline/promises": typeof import("node:readline/promises").default;
        "stream": typeof import("node:stream").default;
        "stream/consumers": typeof import("node:stream/consumers").default;
        "stream/promises": typeof import("node:stream/promises").default;
        "stream/web": typeof import("node:stream/web").default;
        "string_decoder": typeof import("node:string_decoder").default;
        "timers": typeof import("node:timers").default;
        "timers/promises": typeof import("node:timers/promises").default;
        "tls": typeof import("node:tls").default;
        "url": typeof import("node:url").default;
        "util": typeof import("node:util").default;
        "util/types": typeof import("node:util/types").default;
        "ws": typeof import("node:ws").default;
        "zlib": typeof import("node:zlib").default;
    }
    interface MemoryUsage {
        rss: number; heapTotal: number; heapUsed: number; external: number; arrayBuffers: number;
        peakRss: number; memoryLimit: number;
    }
    interface RefCounted { ref():this; unref():this; hasRef():boolean; }
    interface Timeout extends RefCounted {
        refresh():this;
        close():this;
        [Symbol.toPrimitive]():number;
        [Symbol.dispose]():void;
    }
    interface Immediate extends RefCounted { [Symbol.dispose]():void; }
}
declare function setTimeout<T extends any[]>(fn: (this:NodeJS.Timeout,...args: T) => void, ms?: number, ...args: T): NodeJS.Timeout;
declare function setInterval<T extends any[]>(fn: (this:NodeJS.Timeout,...args: T) => void, ms?: number, ...args: T): NodeJS.Timeout;
declare function clearTimeout(id: NodeJS.Timeout|string|number|undefined): void;
declare function clearInterval(id: NodeJS.Timeout|string|number|undefined): void;
declare function setImmediate<T extends any[]>(fn:(this:NodeJS.Immediate,...args:T)=>void,...args:T):NodeJS.Immediate;
declare function clearImmediate(id:NodeJS.Immediate|undefined):void;
declare module "node:timers/promises" {
    export type Options = {signal?: AbortSignal, ref?: boolean};
    export function setTimeout<T = void>(ms?: number, value?: T, options?:Options): Promise<T>;
    export function setImmediate<T = void>(value?:T,options?:Options):Promise<T>;
    export function setInterval<T = void>(ms?:number,value?:T,options?:Options):AsyncIterableIterator<T>;
    export const scheduler:{wait(delay:number,options?:Options):Promise<void>,yield():Promise<void>};
    const timers:{setTimeout:typeof setTimeout,setImmediate:typeof setImmediate,setInterval:typeof setInterval,scheduler:typeof scheduler};
    export default timers;
}
declare module "node:dns" {
    export type ResultOrder = "verbatim"|"ipv4first"|"ipv6first";
    export interface LookupOptions {
        family?:0|4|6|"IPv4"|"IPv6"; all?:boolean; hints?:0;
        order?:ResultOrder; verbatim?:boolean;
    }
    export interface LookupAddress {address:string; family:4|6}
    export interface LookupError extends Error {code:string; hostname:string; syscall:string; errno?:number}
    export type LookupOneOptions = 0|4|6|(LookupOptions & {all?:false});
    export type LookupAllOptions = LookupOptions & {all:true};
    type Single = (err:LookupError|null,address:string,family:4|6)=>void;
    export function lookup(host:string,callback:Single):void;
    export function lookup(host:string,options:LookupOneOptions,callback:Single):void;
    export function lookup(host:string,options:LookupAllOptions,callback:(err:LookupError|null,addresses:LookupAddress[])=>void):void;
    export function lookup(host:string,options:LookupOptions,callback:(err:LookupError|null,result:string|LookupAddress[],family?:4|6)=>void):void;
    export function getServers():string[];
    export function getDefaultResultOrder():ResultOrder;
    export function setDefaultResultOrder(order:ResultOrder):void;
    export const NOTFOUND:"ENOTFOUND";
    export const promises:typeof import("node:dns/promises").default;
    const dns:{lookup:typeof lookup,promises:typeof promises,getServers:typeof getServers,
        getDefaultResultOrder:typeof getDefaultResultOrder,setDefaultResultOrder:typeof setDefaultResultOrder,
        NOTFOUND:typeof NOTFOUND};
    export default dns;
}
declare module "dns" { export * from "node:dns"; export {default} from "node:dns"; }
declare module "node:dns/promises" {
    import type {LookupAddress,LookupOneOptions,LookupAllOptions,LookupOptions} from "node:dns";
    import {getServers,getDefaultResultOrder,setDefaultResultOrder,NOTFOUND} from "node:dns";
    export {getServers,getDefaultResultOrder,setDefaultResultOrder,NOTFOUND};
    export function lookup(host:string,options?:LookupOneOptions):Promise<LookupAddress>;
    export function lookup(host:string,options:LookupAllOptions):Promise<LookupAddress[]>;
    export function lookup(host:string,options:LookupOptions):Promise<LookupAddress|LookupAddress[]>;
    const dns: {lookup: typeof lookup,getServers:typeof getServers,
        getDefaultResultOrder:typeof getDefaultResultOrder,setDefaultResultOrder:typeof setDefaultResultOrder,
        NOTFOUND:typeof NOTFOUND};
    export default dns;
}
declare module "node:dgram" {
    import {EventEmitter} from "node:events";
    export interface SocketOptions {type:"udp4";signal?:AbortSignal;reuseAddr?:boolean}
    export interface AddressInfo {address:string;port:number;family:"IPv4"}
    export interface RemoteInfo extends AddressInfo {size:number}
    export interface BindOptions {port?:number;address?:string;exclusive?:boolean}
    type Data = string | ArrayBufferView;
    type Sent = (error:Error|null,bytes:number)=>void;
    type Message = (msg:Buffer,rinfo:RemoteInfo)=>void;
    export class Socket extends EventEmitter {
        ref():this;
        unref():this;
        constructor(type:"udp4"|SocketOptions,listener?:Message);
        readonly type:"udp4";
        addMembership(multicastAddress:string,interfaceAddress?:string):void;
        dropMembership(multicastAddress:string,interfaceAddress?:string):void;
        setMulticastInterface(interfaceAddress:string):void;
        setMulticastLoopback(flag:boolean):boolean;
        setMulticastTTL(ttl:number):number;
        setTTL(ttl:number):number;
        bind(port?:number,address?:string,callback?:()=>void):this;
        bind(options:number|BindOptions,callback?:()=>void):this;
        bind(callback:()=>void):this;
        on(event:"message",listener:Message):this;
        on(event:string|symbol,listener:(...args:any[])=>void):this;
        connect(port:number,address?:string,callback?:()=>void):void;
        connect(port:number,callback:()=>void):void;
        disconnect():void;
        address():AddressInfo;
        remoteAddress():AddressInfo;
        getSendQueueCount():number;
        getSendQueueSize():number;
        send(data:Data|readonly Data[],callback?:Sent):void;
        send(data:Data|readonly Data[],port:number,address?:string,callback?:Sent):void;
        send(data:Data|readonly Data[],port:number,callback:Sent):void;
        send(data:Data,offset:number,length:number,callback?:Sent):void;
        send(data:Data,offset:number,length:number,port:number,address?:string,callback?:Sent):void;
        send(data:Data,offset:number,length:number,port:number,callback:Sent):void;
        close(callback?:()=>void):this;
    }
    export function createSocket(type:"udp4"|SocketOptions,listener?:Message):Socket;
    const dgram:{createSocket:typeof createSocket,Socket:typeof Socket};
    export default dgram;
}
declare module "dgram" { export * from "node:dgram"; export {default} from "node:dgram"; }
declare module "node:net" {
    import type {EventEmitter as Events} from "node:events";
    export interface SocketConstructorOpts {signal?:AbortSignal}
    type Options = SocketConstructorOpts & {port: number, host?: string, timeout?: number};
    export interface AddressInfo {address:string; family:"IPv4"; port:number}
    export interface DropArgument {
        localAddress:string; localPort:number; localFamily:"IPv4";
        remoteAddress:string; remotePort:number; remoteFamily:"IPv4";
    }
    export interface Socket extends Events {
        address():AddressInfo|{};
        readonly localAddress?:string;
        readonly localPort?:number;
        readonly localFamily?:"IPv4";
        readonly remoteAddress?:string;
        readonly remotePort?:number;
        readonly remoteFamily?:"IPv4";
        readonly bytesRead:number;
        readonly bytesWritten:number;
        readonly readyState:"opening"|"open"|"readOnly"|"writeOnly"|"closed";
        readonly readable:boolean;
        readonly writable:boolean;
        readonly readableEnded:boolean;
        readonly writableEnded:boolean;
        readonly writableFinished:boolean;
        readonly readableDidRead:boolean;
        readonly readableAborted:boolean;
        readonly errored:Error|null;
        ref():this;
        unref():this;
        connect(port:number | Options, listener?:()=>void):this;
        connect(port:number, host:string, listener?:()=>void):this;
        timeout?:number;
        setTimeout(msecs:number,callback?:()=>void):this;
        connecting: boolean;
        destroyed: boolean;
        writableLength: number;
        pause(): this;
        resume(): this;
        readonly readableEncoding:BufferEncoding|null;
        setEncoding(name: BufferEncoding): this;
        write(data: string | Uint8Array, callback?: () => void): boolean;
        end(data?: string | Uint8Array, callback?: () => void): this;
        destroy(error?:Error): this;
    }
    export interface Server extends Events {
        readonly listening:boolean;
        maxConnections?:number;
        getConnections(callback:(error:Error|null,count:number)=>void):this;
        ref():this;
        unref():this;
        listen(port: number | Options, callback?: () => void): this;
        listen(port: number, host: string, callback?: () => void): this;
        address():AddressInfo|null;
        close(callback?:(error?:Error)=>void):this;
    }
    export function createServer(listener?: (socket: Socket) => void): Server;
    export function connect(port: number | Options, listener?: () => void): Socket;
    export function connect(port: number, host: string, listener?: () => void): Socket;
    export const createConnection: typeof connect;
    export function isIP(input:string):0|4|6;
    export function isIPv4(input:string):boolean;
    export function isIPv6(input:string):boolean;
    export const Socket: {new(options?:SocketConstructorOpts):Socket};
    export const Server: {new():Server};
    const net: {Socket:typeof Socket, Server:typeof Server,
        createServer: typeof createServer, connect: typeof connect, createConnection: typeof connect,
        isIP:typeof isIP,isIPv4:typeof isIPv4,isIPv6:typeof isIPv6};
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
        timeout?:number;
    }
    export interface TLSSocket extends Socket {
        readonly encrypted: true;
        readonly authorized: boolean;
    }
    export function createServer(options: Options, listener?: (socket: TLSSocket) => void): Server;
    export function connect(options: Options & {host?: string, port: number, signal?:AbortSignal}, listener?: () => void): TLSSocket;
    export function connect(port: number, host: string, listener?: () => void): TLSSocket;
    const tls: {connect: typeof connect, createServer: typeof createServer};
    export default tls;
}
declare module "node:http" {
    import {EventEmitter} from "node:events";
    import type {Server as NetServer, Socket} from "node:net";
    export interface ServerOptions {
        requestTimeout?:number; headersTimeout?:number;
        keepAliveTimeout?:number; keepAliveTimeoutBuffer?:number;
    }
    export interface Server extends NetServer {
        timeout:number;
        setTimeout(msecs:number,callback?:(socket:Socket)=>void):this;
        requestTimeout:number; headersTimeout:number;
        keepAliveTimeout:number; keepAliveTimeoutBuffer:number;
        maxRequestsPerSocket:number;
        closeIdleConnections():void;
        closeAllConnections():void;
    }
    export type OutgoingHttpHeader = string | number | readonly string[];
    export type OutgoingHttpHeaders = Record<string,OutgoingHttpHeader>;
    type HeaderPairs = OutgoingHttpHeaders | readonly string[];
    export interface IncomingHttpHeaders {
        [name:string]: string | string[] | undefined;
        "set-cookie"?: string[];
        "content-length"?: string;
        "content-type"?: string;
        cookie?: string;
        host?: string;
        connection?: string;
        location?: string;
    }
    export function validateHeaderName(name:string,label?:string):void;
    export function validateHeaderValue(name:string,value:unknown):void;
    export interface AgentOptions {
        maxSockets?: number; maxTotalSockets?: number;
        keepAlive?: boolean; maxFreeSockets?: number; scheduling?: "lifo" | "fifo";
        timeout?: number; agentKeepAliveTimeoutBuffer?: number;
    }
    export class Agent extends EventEmitter {
        constructor(options?: AgentOptions);
        static defaultMaxSockets: number;
        readonly requests: Record<string, ClientRequest[]>;
        readonly totalSocketCount: number;
        maxSockets: number;
        maxTotalSockets: number;
        readonly sockets: Record<string, Socket[]>;
        readonly freeSockets: Record<string, Socket[]>;
        readonly keepAlive: boolean;
        readonly maxFreeSockets: number;
        getName(options?: Options): string;
        destroy(): void;
    }
    export const globalAgent: Agent;
    export interface Options {
        agent?: Agent | false;
        signal?:AbortSignal;
        timeout?: number;
        hostname?: string; host?: string; port?: number; path?: string;
        method?: string; headers?: HeaderPairs;
    }
    export interface IncomingMessage extends EventEmitter {
        setTimeout(msecs:number,callback?:()=>void):this;
        socket: Socket;
        method?: string;
        url?: string;
        statusCode?: number;
        statusMessage?:string;
        httpVersion:string;
        headers: IncomingHttpHeaders;
        rawHeaders:string[];
        readonly headersDistinct:Record<string,string[]>;
        trailers:IncomingHttpHeaders;
        rawTrailers:string[];
        readonly trailersDistinct:Record<string,string[]>;
        complete: boolean;
        readonly aborted:boolean;
        readonly destroyed:boolean;
        readonly readableEncoding:BufferEncoding|null;
        setEncoding(encoding: BufferEncoding): this;
        pause(): this;
        resume(): this;
    }
    export interface OutgoingMessage extends EventEmitter {
        setTimeout(msecs:number,callback?:()=>void):this;
        socket: Socket | null;
        readonly headersSent:boolean;
        readonly writableEnded:boolean;
        setHeader(name:string,value:OutgoingHttpHeader):this;
        appendHeader(name:string,value:OutgoingHttpHeader):this;
        setHeaders(headers:Headers | ReadonlyMap<string,OutgoingHttpHeader>):this;
        hasHeader(name:string):boolean;
        removeHeader(name:string):void;
        getHeader(name:string):OutgoingHttpHeader | undefined;
        getHeaders():OutgoingHttpHeaders;
        getHeaderNames():string[];
        getRawHeaderNames():string[];
        flushHeaders():void;
        addTrailers(headers:OutgoingHttpHeaders | readonly (readonly [string,string])[]):void;
        write(chunk: string | Uint8Array): boolean;
        end(chunk?: string | Uint8Array): this;
        destroy(error?:Error): this;
    }
    export interface ClientRequest extends OutgoingMessage {
        readonly reusedSocket:boolean;
        readonly aborted:boolean;
        readonly destroyed:boolean;
        abort():void;
    }
    export interface ServerResponse extends OutgoingMessage {
        socket: Socket;
        shouldKeepAlive:boolean;
        statusCode: number;
        statusMessage?:string;
        writeHead(status:number,headers?:HeaderPairs):this;
        writeHead(status:number,statusMessage:string,headers?:HeaderPairs):this;
    }
    export type Handler = (request: IncomingMessage, response: ServerResponse) => void;
    export interface RequestFn<T> {
        (target: string | URL | T, listener?: (message: IncomingMessage) => void): ClientRequest;
        (url: string | URL, options: T, listener?: (message: IncomingMessage) => void): ClientRequest;
    }
    export const request: RequestFn<Options>;
    export const get: typeof request;
    export function createServer(handler?: Handler): Server;
    export function createServer(options: ServerOptions, handler?: Handler): Server;
    const http: {Agent: typeof Agent, globalAgent: Agent, request: typeof request, get: typeof get, createServer: typeof createServer,
        validateHeaderName:typeof validateHeaderName,validateHeaderValue:typeof validateHeaderValue};
    export default http;
}
declare module "node:https" {
    import type {Options as TLSOptions} from "node:tls";
    import type {Options, RequestFn, Handler, Server, ServerOptions} from "node:http";
    import {Agent as HttpAgent, type AgentOptions as HTTPAgentOptions} from "node:http";
    export interface AgentOptions extends HTTPAgentOptions, TLSOptions {}
    export class Agent extends HttpAgent {
        constructor(options?:AgentOptions);
        readonly protocol:"https:";
        readonly defaultPort:443;
        getName(options?:Options & TLSOptions):string;
    }
    export const globalAgent:Agent;
    export const request: RequestFn<Options & TLSOptions & {agent?: Agent | false}>;
    export const get: typeof request;
    export function createServer(options: TLSOptions & ServerOptions, handler?: Handler): Server;
    const https: {Agent:typeof Agent, globalAgent:typeof globalAgent, request: typeof request, get: typeof get, createServer: typeof createServer};
    export default https;
}
declare module "node:fs/promises" {
    import type {EventEmitter} from "node:events";
    export interface IOOptions {offset?: number; length?: number; position?: number | null}
    interface ReadResult<T> {bytesRead: number; buffer: T}
    interface WriteResult<T> {bytesWritten: number; buffer: T}
    export interface FileHandle extends EventEmitter {
        [Symbol.asyncDispose](): Promise<void>;
        readonly fd: number;
        readLines(options?:import("node:fs").ReadStreamOptions):import("node:readline").Interface;
        createReadStream(options?:import("node:fs").ReadStreamOptions):import("node:fs").ReadStream;
        readableWebStream(options?:{type?:"bytes";autoClose?:boolean}):ReadableStream<Uint8Array>;
        createWriteStream(options?:import("node:fs").WriteStreamOptions):import("node:fs").WriteStream;
        stat(options?:{bigint?:false}):Promise<Stats>;
        stat(options:{bigint:true}):Promise<BigIntStats>;
        stat(options:{bigint?:boolean}):Promise<Stats|BigIntStats>;
        readv<T extends readonly ArrayBufferView[]>(buffers: T, position?: number | null):
            Promise<{bytesRead: number; buffers: T}>;
        writev<T extends readonly ArrayBufferView[]>(buffers: T, position?: number | null):
            Promise<{bytesWritten: number; buffers: T}>;
        read<T extends ArrayBufferView = Buffer>(options?: IOOptions & {buffer?: T}): Promise<ReadResult<T>>;
        read<T extends ArrayBufferView>(buffer: T, offset?: number | IOOptions,
            length?: number, position?: number | null): Promise<ReadResult<T>>;
        readFile(options?: BinaryOptions): Promise<Buffer>;
        readFile(options: TextOptions): Promise<string>;
        write<T extends ArrayBufferView>(buffer: T, offset?: number | IOOptions,
            length?: number, position?: number | null): Promise<WriteResult<T>>;
        write(value: string, position?: number | null, encoding?: Encoding): Promise<WriteResult<string>>;
        appendFile(data: Data, options?: WriteOptions): Promise<void>;
        sync(): Promise<void>;
        datasync(): Promise<void>;
        truncate(len?: number): Promise<void>;
        writeFile(data: Data, options?: WriteOptions): Promise<void>;
        close(): Promise<void>;
    }
    export const constants: Readonly<{O_RDONLY:0; O_WRONLY:1; O_RDWR:2; O_CREAT:64; O_EXCL:128;
        O_TRUNC:512; O_APPEND:1024; F_OK:0; COPYFILE_EXCL:1; COPYFILE_FICLONE:2; COPYFILE_FICLONE_FORCE:4}>;
    export type OpenFlags = "r" | "r+" | "w" | "w+" | "a" | "a+" | "ax" | "xa" | "ax+" | "xa+" |
        "wx" | "xw" | "wx+" | "xw+" | number;
    export function open(path: string, flags?: OpenFlags): Promise<FileHandle>;
    export function copyFile(src:string,dest:string,mode?:number):Promise<void>;
    export interface CopyOptions {
        recursive?:boolean; force?:boolean; errorOnExist?:boolean; mode?:number;
        filter?:(source:string,destination:string)=>boolean|Promise<boolean>;
        dereference?:boolean; verbatimSymlinks?:boolean; preserveTimestamps?:false;
    }
    export interface RmOptions {recursive?:boolean;force?:boolean;maxRetries?:number;retryDelay?:number}
    export function cp(src:string,dest:string,options?:CopyOptions):Promise<void>;
    export function truncate(path: string, len?: number): Promise<void>;
    type Encoding = BufferEncoding;
    type FileChunk = string | ArrayBufferView | ArrayBuffer;
    export type Data = FileChunk | Iterable<FileChunk> | AsyncIterable<FileChunk>;
    export type TextOptions = Encoding | {encoding: Encoding; signal?:AbortSignal};
    export type BinaryOptions = null | {encoding?:null; signal?:AbortSignal};
    export type WriteOptions = Encoding | {encoding?:Encoding|null; signal?:AbortSignal; flag?:Exclude<OpenFlags,"r">};
    export function readFile(path: string | FileHandle,options?:BinaryOptions): Promise<Buffer>;
    export function readFile(path: string | FileHandle, options: TextOptions): Promise<string>;
    export function writeFile(path: string | FileHandle, data: Data, options?: WriteOptions): Promise<void>;
    export function appendFile(path: string | FileHandle, data: Data, options?: WriteOptions): Promise<void>;
    export function mkdir(path: string, options?: {recursive?: boolean}): Promise<void>;
    export type PathLike = string | Buffer | URL;
    export type PathTextOptions = BufferEncoding | {encoding?:BufferEncoding|null} | null;
    export type PathBufferOptions = "buffer" | {encoding:"buffer"};
    export function realpath(path:PathLike,options:PathBufferOptions):Promise<Buffer>;
    export function realpath(path:PathLike,options?:PathTextOptions):Promise<string>;
    export function mkdtemp(prefix:PathLike,options:PathBufferOptions):Promise<Buffer>;
    export function mkdtemp(prefix:PathLike,options?:PathTextOptions):Promise<string>;
    export interface DisposableTempDir<T extends string|Buffer = string> {
        path:T;
        remove():Promise<void>;
        [Symbol.asyncDispose]():Promise<void>;
    }
    export function mkdtempDisposable(prefix:PathLike,options:PathBufferOptions):Promise<DisposableTempDir<Buffer>>;
    export function mkdtempDisposable(prefix:PathLike,options?:PathTextOptions):Promise<DisposableTempDir>;
    import type {Dir,Dirent,DirOptions,DirNames,DirTypes} from "node:fs";
    export function opendir(path:string,options:DirOptions<"buffer">|"buffer"):Promise<Dir<Buffer>>;
    export function opendir(path:string,options?:DirOptions|BufferEncoding):Promise<Dir>;
    export function readdir(path:string,options:DirTypes<"buffer">):Promise<Dirent<Buffer>[]>;
    export function readdir(path:string,options:DirTypes):Promise<Dirent[]>;
    export function readdir(path:string,options:DirNames<"buffer">|"buffer"):Promise<Buffer[]>;
    export function readdir(path:string,options?:DirNames|BufferEncoding):Promise<string[]>;
    interface StatsBase<T> {
        size: T;
        mtime: Date;
        mtimeMs: T;
        isDirectory(): boolean;
        isFile(): boolean;
        isSymbolicLink():boolean;
        isBlockDevice():boolean;
        isCharacterDevice():boolean;
        isFIFO():boolean;
        isSocket():boolean;
    }
    export interface Stats extends StatsBase<number> {}
    export interface BigIntStats extends StatsBase<bigint> {mtimeNs:bigint}
    import type {StatsFs,BigIntStatsFs} from "node:fs";
    export function statfs(path:PathLike,options?:{bigint?:false}):Promise<StatsFs>;
    export function statfs(path:PathLike,options:{bigint:true}):Promise<BigIntStatsFs>;
    export function statfs(path:PathLike,options:{bigint?:boolean}):Promise<StatsFs|BigIntStatsFs>;
    export function stat(path:string,options?:{bigint?:false}):Promise<Stats>;
    export function stat(path:string,options:{bigint:true}):Promise<BigIntStats>;
    export function stat(path:string,options:{bigint?:boolean}):Promise<Stats|BigIntStats>;
    export function unlink(path: string): Promise<void>;
    export function rm(path: string, options?: RmOptions): Promise<void>;
    export function rmdir(path: string): Promise<void>;
    export function rename(from: string, to: string): Promise<void>;
    export function access(path: string, mode?: 0): Promise<void>;
    const fs: {constants:typeof constants, open: typeof open, truncate:typeof truncate, cp:typeof cp, copyFile:typeof copyFile, readFile: typeof readFile, writeFile: typeof writeFile, appendFile: typeof appendFile,
        statfs:typeof statfs,
        mkdir: typeof mkdir, opendir:typeof opendir, readdir: typeof readdir, stat: typeof stat, unlink: typeof unlink,
        realpath:typeof realpath, mkdtemp:typeof mkdtemp, mkdtempDisposable:typeof mkdtempDisposable,
        rm: typeof rm, rmdir: typeof rmdir, rename: typeof rename, access: typeof access};
    export default fs;
}
declare module "node:fs" {
    import promises from "node:fs/promises";
    import {Readable,Writable} from "node:stream";
    export {promises};
    export const constants: typeof promises.constants;
    export interface ReadStreamOptions {
        flags?:"r"; encoding?:BufferEncoding|null; start?:number; end?:number;
        highWaterMark?:number; signal?:AbortSignal; autoClose?:boolean;
        fd?:number|import("node:fs/promises").FileHandle;
    }
    export class ReadStream extends Readable {
        constructor(path:string,options?:ReadStreamOptions|BufferEncoding);
        constructor(path:null|undefined,options:ReadStreamOptions & {fd:number|import("node:fs/promises").FileHandle});
        readonly fd:number|null;
        readonly path:string|undefined;
        readonly autoClose:boolean;
        readonly pending:boolean;
        readonly bytesRead:number;
        readonly closed:boolean;
        readonly readableHighWaterMark:number;
        close(callback?:()=>void):void;
    }
    export function createReadStream(path:string,options?:ReadStreamOptions|BufferEncoding):ReadStream;
    export function openAsBlob(path:string|Buffer|URL,options?:{type?:string}):Promise<Blob>;
    export function createReadStream(path:null|undefined,options:ReadStreamOptions & {fd:number|import("node:fs/promises").FileHandle}):ReadStream;
    export interface WriteStreamOptions {
        encoding?:BufferEncoding; atomic?:true; flags?:Exclude<import("node:fs/promises").OpenFlags,"r">;
        highWaterMark?:number; signal?:AbortSignal; start?:number; autoClose?:boolean;
        fd?:number|import("node:fs/promises").FileHandle; flush?:boolean;
    }
    type AttachedWriter=WriteStreamOptions & {fd:number|import("node:fs/promises").FileHandle};
    export class WriteStream extends Writable {
        constructor(path:string,options?:BufferEncoding|WriteStreamOptions);
        constructor(path:null|undefined,options:AttachedWriter);
        readonly fd:number|null;
        readonly path:string|undefined;
        readonly pending:boolean;
        readonly bytesWritten:number;
        readonly autoClose:boolean;
        close(callback?:()=>void):void;
    }
    export function createWriteStream(path:string,options?:BufferEncoding|WriteStreamOptions):WriteStream;
    export function createWriteStream(path:null|undefined,options:AttachedWriter):WriteStream;
    type Done = (error:Error|null)=>void;
    type Callback<T> = (error:Error|null,value:T)=>void;
    export type DirOptions<E=BufferEncoding> = {bufferSize?:number;recursive?:boolean} &
        (E extends "buffer" ? {encoding:E} : {encoding?:E});
    export type DirNames<E=BufferEncoding> = DirOptions<E> & {withFileTypes?:false};
    export type DirTypes<E=BufferEncoding> = DirOptions<E> & {withFileTypes:true};
    export class Dirent<T extends string|Buffer=string> {
        private constructor();
        readonly name:T;
        readonly parentPath:string;
        isFile():boolean;
        isDirectory():boolean;
        isBlockDevice():boolean;
        isCharacterDevice():boolean;
        isSymbolicLink():boolean;
        isFIFO():boolean;
        isSocket():boolean;
    }
    export class Dir<T extends string|Buffer=string> implements AsyncIterable<Dirent<T>> {
        [Symbol.dispose]():void;
        readSync():Dirent<T>|null;
        closeSync():void;
        [Symbol.asyncDispose](): Promise<void>;
        private constructor();
        readonly path:string;
        read():Promise<Dirent<T>|null>;
        read(callback:Callback<Dirent<T>|null>):void;
        close():Promise<void>;
        close(callback:Done):void;
        entries():AsyncIterableIterator<Dirent<T>>;
        [Symbol.asyncIterator]():AsyncIterableIterator<Dirent<T>>;
    }
    import type {Data,TextOptions,BinaryOptions,WriteOptions,IOOptions,OpenFlags} from "node:fs/promises";
    import type {PathLike,PathTextOptions,PathBufferOptions,BigIntStats} from "node:fs/promises";
    export type {PathLike,BigIntStats};
    export type Stats=import("node:fs/promises").Stats;
    export const Stats:abstract new (...args:never[])=>Stats;
    export function existsSync(path:PathLike):boolean;
    type SyncWriteOptions = BufferEncoding | {encoding?:BufferEncoding|null; flag?:Exclude<OpenFlags,"r">; flush?:boolean};
    export function writeFileSync(path:PathLike|number,data:string|ArrayBufferView,options?:SyncWriteOptions):void;
    export function appendFileSync(path:PathLike|number,data:string|ArrayBufferView,options?:SyncWriteOptions):void;
    export function openSync(path:PathLike,flags?:OpenFlags):number;
    export function closeSync(fd:number):void;
    export function fsyncSync(fd:number):void;
    export function fdatasyncSync(fd:number):void;
    export function ftruncateSync(fd:number,len?:number):void;
    export function readSync(fd:number,buffer:ArrayBufferView,options?:IOOptions):number;
    export function readSync(fd:number,buffer:ArrayBufferView,offset:number,length:number,position:number|null):number;
    export function writeSync(fd:number,text:string,position?:number|null,encoding?:BufferEncoding):number;
    export function writeSync(fd:number,buffer:ArrayBufferView,options?:IOOptions):number;
    export function writeSync(fd:number,buffer:ArrayBufferView,offset:number,length?:number,position?:number|null):number;
    export function readvSync(fd:number,buffers:readonly ArrayBufferView[],position?:number|null):number;
    export const writevSync:typeof readvSync;
    export function truncateSync(path:PathLike,len?:number):void;
    export function unlinkSync(path:PathLike):void;
    export function rmdirSync(path:PathLike):void;
    export function copyFileSync(src:PathLike,dest:PathLike,mode?:number):void;
    export function renameSync(src:PathLike,dest:PathLike):void;
    export function mkdirSync(path:PathLike,options?:{recursive?:false}):void;
    export function mkdirSync(path:PathLike,options:{recursive:boolean}):string|undefined;
    export function rmSync(path:PathLike,options?:{recursive?:boolean;force?:boolean;maxRetries?:0}):void;
    export function accessSync(path:PathLike,mode?:0):void;
    export function statSync(path:PathLike,options?:{throwIfNoEntry?:true;bigint?:false}):Stats;
    export function statSync(path:PathLike,options:{throwIfNoEntry?:boolean;bigint?:false}):Stats|undefined;
    export function statSync(path:PathLike,options:{throwIfNoEntry?:true;bigint:true}):BigIntStats;
    export function statSync(path:PathLike,options:{throwIfNoEntry?:boolean;bigint?:boolean}):Stats|BigIntStats|undefined;
    interface StatsFsBase<T> {
        type:T; bsize:T; frsize:T; blocks:T; bfree:T; bavail:T; files:T; ffree:T;
    }
    export interface StatsFs extends StatsFsBase<number> {}
    export interface BigIntStatsFs extends StatsFsBase<bigint> {}
    export function statfsSync(path:PathLike,options?:{bigint?:false}):StatsFs;
    export function statfsSync(path:PathLike,options:{bigint:true}):BigIntStatsFs;
    export function statfsSync(path:PathLike,options:{bigint?:boolean}):StatsFs|BigIntStatsFs;
    export function statfs(path:PathLike,cb:Callback<StatsFs>):void;
    export function statfs(path:PathLike,options:{bigint?:false},cb:Callback<StatsFs>):void;
    export function statfs(path:PathLike,options:{bigint:true},cb:Callback<BigIntStatsFs>):void;
    export function statfs(path:PathLike,options:{bigint?:boolean},cb:Callback<StatsFs|BigIntStatsFs>):void;
    export function fstatSync(fd:number,options?:{bigint?:false}):Stats;
    export function fstatSync(fd:number,options:{bigint:true}):BigIntStats;
    export function fstatSync(fd:number,options:{bigint?:boolean}):Stats|BigIntStats;
    export function readFileSync(path:PathLike|number,options?:null|{encoding?:null;flag?:"r"|0}):Buffer;
    export function readFileSync(path:PathLike|number,options:BufferEncoding|{encoding:BufferEncoding;flag?:"r"|0}):string;
    export function realpathSync(path:PathLike,options:PathBufferOptions):Buffer;
    export function realpathSync(path:PathLike,options?:PathTextOptions):string;
    export namespace realpathSync { const native:typeof realpathSync; }
    export function opendirSync(path:PathLike,options:DirOptions<"buffer">|"buffer"):Dir<Buffer>;
    export function opendirSync(path:PathLike,options?:DirOptions|BufferEncoding):Dir;
    export function readdirSync(path:PathLike,options:DirTypes<"buffer">):Dirent<Buffer>[];
    export function readdirSync(path:PathLike,options:DirTypes):Dirent[];
    export function readdirSync(path:PathLike,options:DirNames<"buffer">|"buffer"):Buffer[];
    export function readdirSync(path:PathLike,options?:DirNames|BufferEncoding):string[];
    type Transfer<T> = (error:Error|null,count:number,buffer:T)=>void;
    export function open(path:string,cb:Callback<number>):void;
    export function open(path:string,flags:OpenFlags,cb:Callback<number>):void;
    export function close(fd:number,cb?:Done):void;
    export function fsync(fd:number,cb:Done):void;
    export function fdatasync(fd:number,cb:Done):void;
    export function ftruncate(fd:number,cb:Done):void;
    export function ftruncate(fd:number,length:number,cb:Done):void;
    export function read(fd:number,cb:Transfer<Buffer>):void;
    export function read<T extends ArrayBufferView>(fd:number,buffer:T,cb:Transfer<T>):void;
    export function read<T extends ArrayBufferView=Buffer>(fd:number,options:IOOptions & {buffer?:T},cb:Transfer<T>):void;
    export function read<T extends ArrayBufferView>(fd:number,buffer:T,options:IOOptions,cb:Transfer<T>):void;
    export function read<T extends ArrayBufferView>(fd:number,buffer:T,offset:number,length:number,position:number|null,cb:Transfer<T>):void;
    export function write<T extends string|ArrayBufferView>(fd:number,value:T,cb:Transfer<T>):void;
    export function write(fd:number,value:string,position:number|null,cb:Transfer<string>):void;
    export function write(fd:number,value:string,position:number|null,encoding:BufferEncoding,cb:Transfer<string>):void;
    export function write<T extends ArrayBufferView>(fd:number,buffer:T,options:IOOptions|number,cb:Transfer<T>):void;
    export function write<T extends ArrayBufferView>(fd:number,buffer:T,offset:number,length:number,cb:Transfer<T>):void;
    export function write<T extends ArrayBufferView>(fd:number,buffer:T,offset:number,length:number,position:number|null,cb:Transfer<T>):void;
    export function readv<T extends readonly ArrayBufferView[]>(fd:number,buffers:T,cb:Transfer<T>):void;
    export function readv<T extends readonly ArrayBufferView[]>(fd:number,buffers:T,position:number|null,cb:Transfer<T>):void;
    export const writev:typeof readv;
    export function copyFile(src:string,dest:string,cb:Done):void;
    export function cp(src:string,dest:string,cb:Done):void;
    export function cp(src:string,dest:string,options:import("node:fs/promises").CopyOptions,cb:Done):void;
    export function copyFile(src:string,dest:string,mode:number,cb:Done):void;
    export function truncate(path:string,cb:Done):void;
    export function truncate(path:string,len:number,cb:Done):void;
    export function readFile(path:string|number,cb:Callback<Buffer>):void;
    export function readFile(path:string|number,options:BinaryOptions,cb:Callback<Buffer>):void;
    export function readFile(path:string|number,options:TextOptions,cb:Callback<string>):void;
    export function writeFile(path:string|number,data:Data,cb:Done):void;
    export function writeFile(path:string|number,data:Data,options:WriteOptions,cb:Done):void;
    export function appendFile(path:string|number,data:Data,cb:Done):void;
    export function appendFile(path:string|number,data:Data,options:WriteOptions,cb:Done):void;
    export function mkdir(path:string,cb:Done):void;
    export function mkdir(path:string,options:{recursive?:boolean},cb:Done):void;
    import type {PathLike,PathTextOptions,PathBufferOptions} from "node:fs/promises";
    export {PathLike};
    interface PathCallback {
        (path:PathLike,cb:Callback<string>):void;
        (path:PathLike,options:PathTextOptions,cb:Callback<string>):void;
        (path:PathLike,options:PathBufferOptions,cb:Callback<Buffer>):void;
    }
    export const realpath: PathCallback & {native:PathCallback};
    export const mkdtemp: PathCallback;
    export function opendir(path:string,cb:Callback<Dir>):void;
    export function opendir(path:string,options:DirOptions<"buffer">|"buffer",cb:Callback<Dir<Buffer>>):void;
    export function opendir(path:string,options:DirOptions|BufferEncoding,cb:Callback<Dir>):void;
    export function readdir(path:string,cb:Callback<string[]>):void;
    export function readdir(path:string,options:DirTypes<"buffer">,cb:Callback<Dirent<Buffer>[]>):void;
    export function readdir(path:string,options:DirTypes,cb:Callback<Dirent[]>):void;
    export function readdir(path:string,options:DirNames<"buffer">|"buffer",cb:Callback<Buffer[]>):void;
    export function readdir(path:string,options:DirNames|BufferEncoding,cb:Callback<string[]>):void;
    export function stat(path:string,cb:Callback<Stats>):void;
    export function stat(path:string,options:{bigint?:false},cb:Callback<Stats>):void;
    export function stat(path:string,options:{bigint:true},cb:Callback<BigIntStats>):void;
    export function fstat(fd:number,cb:Callback<Stats>):void;
    export function fstat(fd:number,options:{bigint?:false},cb:Callback<Stats>):void;
    export function fstat(fd:number,options:{bigint:true},cb:Callback<BigIntStats>):void;
    export function unlink(path:string,cb:Done):void;
    export function rm(path:string,cb:Done):void;
    export function rm(path:string,options:import("node:fs/promises").RmOptions,cb:Done):void;
    export function rmdir(path:string,cb:Done):void;
    export function rename(from:string,to:string,cb:Done):void;
    export function access(path:string,cb:Done):void;
    const fs: {promises: typeof promises, constants:typeof constants, truncate:typeof truncate, cp:typeof cp, copyFile:typeof copyFile, createWriteStream: typeof createWriteStream,
        WriteStream:typeof WriteStream,
        statfs:typeof statfs,statfsSync:typeof statfsSync,
        Stats:typeof Stats,fstat:typeof fstat,fstatSync:typeof fstatSync,
        open:typeof open,close:typeof close,read:typeof read,write:typeof write,readv:typeof readv,writev:typeof writev,
        readFileSync:typeof readFileSync,existsSync:typeof existsSync,accessSync:typeof accessSync,
        openSync:typeof openSync,
        closeSync:typeof closeSync,
        readSync:typeof readSync,
        writeSync:typeof writeSync,
        readvSync:typeof readvSync,
        writevSync:typeof writevSync,
        fsyncSync:typeof fsyncSync,
        fdatasyncSync:typeof fdatasyncSync,
        ftruncateSync:typeof ftruncateSync,
        writeFileSync:typeof writeFileSync,
        appendFileSync:typeof appendFileSync,
        truncateSync:typeof truncateSync,
        unlinkSync:typeof unlinkSync,
        rmdirSync:typeof rmdirSync,
        copyFileSync:typeof copyFileSync,
        renameSync:typeof renameSync,
        mkdirSync:typeof mkdirSync,
        rmSync:typeof rmSync,
        opendirSync:typeof opendirSync,
        statSync:typeof statSync,realpathSync:typeof realpathSync,readdirSync:typeof readdirSync,
        fsync:typeof fsync,fdatasync:typeof fdatasync,ftruncate:typeof ftruncate,
        createReadStream:typeof createReadStream, ReadStream:typeof ReadStream,
        openAsBlob:typeof openAsBlob,
        readFile:typeof readFile,writeFile:typeof writeFile,appendFile:typeof appendFile,
        mkdir:typeof mkdir,Dir:typeof Dir,Dirent:typeof Dirent,opendir:typeof opendir,readdir:typeof readdir,stat:typeof stat,unlink:typeof unlink,
        realpath:typeof realpath,mkdtemp:typeof mkdtemp,
        rm:typeof rm,rmdir:typeof rmdir,rename:typeof rename,access:typeof access};
    export default fs;
}
/** Listener accepted by `EventTarget`: a callback or a `{ handleEvent }` object. */
type EventListener = ((event: any) => void) | { handleEvent(event: any): void };

interface EventInit {
  bubbles?: boolean;
  cancelable?: boolean;
  composed?: boolean;
}

/** Only `once` is behavioural here; other flags are accepted for Web-shape compatibility. */
type AddEventListenerOptions = { once?: boolean; capture?: boolean; passive?: boolean };

declare class Event {
  constructor(type: string, init?: EventInit);
  readonly type: string;
  readonly target: EventTarget | null;
  currentTarget: EventTarget | null;
  readonly eventPhase: number;
  /** Milliseconds since process start from the monotonic `performance.now()` clock. */
  readonly timeStamp: number;
  readonly bubbles: boolean;
  readonly cancelable: boolean;
  readonly composed: boolean;
  defaultPrevented: boolean;
  preventDefault(): void;
  stopPropagation(): void;
  stopImmediatePropagation(): void;
  composedPath(): EventTarget[];
}

interface CustomEventInit<T = unknown> extends EventInit {
  detail?: T;
}

declare class CustomEvent<T = unknown> extends Event {
  constructor(type: string, init?: CustomEventInit<T>);
  readonly detail: T;
}

declare class EventTarget {
  constructor();
  addEventListener(type: string, listener: EventListener | null, options?: boolean | AddEventListenerOptions): void;
  removeEventListener(type: string, listener: EventListener | null, options?: boolean | { capture?: boolean }): void;
  dispatchEvent(event: Event | { type: string }): boolean;
}

declare function structuredClone<T>(value: T): T;
interface PerformanceMarkOptions { startTime?: number; detail?: unknown; }
interface PerformanceMeasureOptions { start?: string | number; end?: string | number; duration?: number; detail?: unknown; }
interface PerformanceObserverInit { type?: string; entryTypes?: readonly string[]; buffered?: boolean; }
declare module "node:async_hooks" {
    export interface AsyncLocalStorageOptions<T> {defaultValue?:T; name?:string}
    export class AsyncLocalStorage<T> {
        constructor(options?:AsyncLocalStorageOptions<T>);
        readonly name:string;
        static bind<F extends (...args:any[])=>any>(fn:F):F;
        static snapshot():<R,A extends any[]>(fn:(...args:A)=>R,...args:A)=>R;
        disable():void;
        enterWith(store:T):void;
        getStore():T|undefined;
        run<R,A extends any[]>(store:T,fn:(...args:A)=>R,...args:A):R;
        exit<R,A extends any[]>(fn:(...args:A)=>R,...args:A):R;
        withScope(store:T):Disposable & {dispose():void};
    }
    const hooks:{AsyncLocalStorage:typeof AsyncLocalStorage};
    export default hooks;
}
declare module "async_hooks" {
    export * from "node:async_hooks";
    export {default} from "node:async_hooks";
}
// Adapted from @types/node 25.6.0 under the MIT notice below.
declare module "node:diagnostics_channel" {
    export interface ScopedStore<T> {withScope(value:T):Disposable}
    export interface BoundedHandlers {start?:ChannelListener;end?:ChannelListener}
    export class BoundedChannel {
        constructor(name:string|{start:Channel;end:Channel});
        readonly start:Channel;
        readonly end:Channel;
        readonly hasSubscribers:boolean;
        subscribe(handlers:BoundedHandlers):void;
        unsubscribe(handlers:BoundedHandlers):boolean;
        withScope(context?:object):Disposable;
        run<T,A extends any[],R>(context:object,fn:(this:T,...args:A)=>R,thisArg?:T,...args:A):R;
    }
    export function boundedChannel(name:string|{start:Channel;end:Channel}):BoundedChannel;
    export function hasSubscribers(name: string | symbol): boolean;
    export function channel(name: string | symbol): Channel;
    export type ChannelListener = (message: unknown, name: string | symbol) => void;
    export function subscribe(name: string | symbol, onMessage: ChannelListener): void;
    export function unsubscribe(name: string | symbol, onMessage: ChannelListener): boolean;
    export function tracingChannel<
        StoreType = unknown,
        ContextType extends object = StoreType extends object ? StoreType : object,
    >(
        nameOrChannels: string | TracingChannelCollection<StoreType, ContextType>,
    ): TracingChannel<StoreType, ContextType>;
    export class Channel<StoreType = unknown, ContextType = StoreType> {
        readonly name: string | symbol;
        readonly hasSubscribers: boolean;
        private constructor(name: string | symbol);
        publish(message: unknown): void;
        subscribe(onMessage: ChannelListener): void;
        unsubscribe(onMessage: ChannelListener): boolean;
        withStoreScope(data:ContextType):Disposable;
        bindStore(store: ScopedStore<StoreType>, transform?: (context: ContextType) => StoreType): void;
        unbindStore(store: ScopedStore<StoreType>): boolean;
        runStores<ThisArg = any, Args extends any[] = any[], Result = any>(
            context: ContextType,
            fn: (this: ThisArg, ...args: Args) => Result,
            thisArg?: ThisArg,
            ...args: Args
        ): Result;
    }
    export interface TracingChannelSubscribers<ContextType extends object> {
        start: (message: ContextType) => void;
        end: (
            message: ContextType & {
                error?: unknown;
                result?: unknown;
            },
        ) => void;
        asyncStart: (
            message: ContextType & {
                error?: unknown;
                result?: unknown;
            },
        ) => void;
        asyncEnd: (
            message: ContextType & {
                error?: unknown;
                result?: unknown;
            },
        ) => void;
        error: (
            message: ContextType & {
                error: unknown;
            },
        ) => void;
    }
    export interface TracingChannelCollection<StoreType = unknown, ContextType = StoreType> {
        start: Channel<StoreType, ContextType>;
        end: Channel<StoreType, ContextType>;
        asyncStart: Channel<StoreType, ContextType>;
        asyncEnd: Channel<StoreType, ContextType>;
        error: Channel<StoreType, ContextType>;
    }
    export interface TracingChannel<StoreType = unknown, ContextType extends object = {}> {
        start: Channel<StoreType, ContextType>;
        end: Channel<StoreType, ContextType>;
        asyncStart: Channel<StoreType, ContextType>;
        asyncEnd: Channel<StoreType, ContextType>;
        error: Channel<StoreType, ContextType>;
        subscribe(subscribers: Partial<TracingChannelSubscribers<ContextType>>): void;
        unsubscribe(subscribers: Partial<TracingChannelSubscribers<ContextType>>): boolean;
        traceSync<ThisArg = any, Args extends any[] = any[], Result = any>(
            fn: (this: ThisArg, ...args: Args) => Result,
            context?: ContextType,
            thisArg?: ThisArg,
            ...args: Args
        ): Result;
        tracePromise<ThisArg = any, Args extends any[] = any[], Result = any>(
            fn: (this: ThisArg, ...args: Args) => Promise<Result>,
            context?: ContextType,
            thisArg?: ThisArg,
            ...args: Args
        ): Promise<Result>;
        traceCallback<ThisArg = any, Args extends any[] = any[], Result = any>(
            fn: (this: ThisArg, ...args: Args) => Result,
            position?: number,
            context?: ContextType,
            thisArg?: ThisArg,
            ...args: Args
        ): Result;
        readonly hasSubscribers: boolean;
    }
    const dc:{channel:typeof channel,subscribe:typeof subscribe,unsubscribe:typeof unsubscribe,
        hasSubscribers:typeof hasSubscribers,tracingChannel:typeof tracingChannel,
        boundedChannel:typeof boundedChannel,Channel:typeof Channel,BoundedChannel:typeof BoundedChannel};
    export default dc;
}
declare module "diagnostics_channel" {
    export {default} from "node:diagnostics_channel";
    export * from "node:diagnostics_channel";
}
declare module "node:perf_hooks" {
    export class PerformanceEntry {
        protected constructor();
        readonly name: string;
        readonly entryType: string;
        readonly startTime: number;
        readonly duration: number;
        readonly detail: unknown;
        toJSON(): object;
    }
    export class PerformanceMark extends PerformanceEntry {
        constructor(name: string, options?: PerformanceMarkOptions);
    }
    export class PerformanceMeasure extends PerformanceEntry {}
    export class PerformanceObserverEntryList {
        private constructor();
        getEntries(): PerformanceEntry[];
        getEntriesByName(name: string, type?: string): PerformanceEntry[];
        getEntriesByType(type: string): PerformanceEntry[];
    }
    export class PerformanceObserver {
        static readonly supportedEntryTypes: readonly string[];
        constructor(callback: (list: PerformanceObserverEntryList, observer: PerformanceObserver) => void);
        observe(options: PerformanceObserverInit): void;
        disconnect(): void;
        takeRecords(): PerformanceEntry[];
    }
    export function timerify<T extends (...args:any[])=>any>(fn:T, options?: {histogram?: {record(ns:number):void}}): T;
    export class Performance extends EventTarget {
        private constructor();
        readonly timeOrigin: number;
        now(): number;
        mark(name: string, options?: PerformanceMarkOptions): PerformanceMark;
        measure(name: string, startOrOptions?: string | PerformanceMeasureOptions, end?: string): PerformanceMeasure;
        clearMarks(name?: string): void;
        clearMeasures(name?: string): void;
        getEntries(): PerformanceEntry[];
        getEntriesByName(name: string, type?: string): PerformanceEntry[];
        getEntriesByType(type: string): PerformanceEntry[];
        timerify: typeof timerify;
        toJSON(): object;
    }
    export const performance: Performance;
    const hooks: {performance: Performance; Performance: typeof Performance; PerformanceEntry: typeof PerformanceEntry;
        PerformanceMark: typeof PerformanceMark; PerformanceMeasure: typeof PerformanceMeasure;
        PerformanceObserver: typeof PerformanceObserver; PerformanceObserverEntryList: typeof PerformanceObserverEntryList;
        timerify: typeof timerify};
    export default hooks;
}
declare module "perf_hooks" { export * from "node:perf_hooks"; export {default} from "node:perf_hooks"; }
declare const performance: import("node:perf_hooks").Performance;
type Performance = import("node:perf_hooks").Performance;
declare const Performance: typeof import("node:perf_hooks").Performance;
type PerformanceEntry = import("node:perf_hooks").PerformanceEntry;
declare const PerformanceEntry: typeof import("node:perf_hooks").PerformanceEntry;
type PerformanceMark = import("node:perf_hooks").PerformanceMark;
declare const PerformanceMark: typeof import("node:perf_hooks").PerformanceMark;
type PerformanceMeasure = import("node:perf_hooks").PerformanceMeasure;
declare const PerformanceMeasure: typeof import("node:perf_hooks").PerformanceMeasure;
type PerformanceObserver = import("node:perf_hooks").PerformanceObserver;
declare const PerformanceObserver: typeof import("node:perf_hooks").PerformanceObserver;
type PerformanceObserverEntryList = import("node:perf_hooks").PerformanceObserverEntryList;
declare const PerformanceObserverEntryList: typeof import("node:perf_hooks").PerformanceObserverEntryList;
declare class AbortSignal extends EventTarget {
    static abort(reason?: any): AbortSignal;
    static any(signals: Iterable<AbortSignal>): AbortSignal;
    onabort: ((event: Event) => void) | null;
    readonly aborted: boolean;
    readonly reason: any;
    static timeout(ms: number): AbortSignal;
    throwIfAborted(): void;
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
    getSetCookie():string[];
    entries():IterableIterator<[string,string]>;
    keys():IterableIterator<string>;
    values():IterableIterator<string>;
    [Symbol.iterator]():IterableIterator<[string,string]>;
    has(key: string): boolean;
    delete(key: string): void;
    forEach(fn: (value: string, key: string, headers: Headers) => void): void;
}
type BlobPart = Blob | ArrayBuffer | ArrayBufferView | string;
interface BlobPropertyBag {type?:string;endings?:"transparent"|"native"}
declare class Blob {
    constructor(parts?:Iterable<BlobPart>,options?:BlobPropertyBag);
    readonly size:number;
    readonly type:string;
    slice(start?:number,end?:number,contentType?:string):Blob;
    arrayBuffer():Promise<ArrayBuffer>;
    bytes():Promise<Uint8Array>;
    text():Promise<string>;
    stream():FetchBody;
}
declare class File extends Blob {
    constructor(parts:Iterable<BlobPart>,name:string,options?:BlobPropertyBag & {lastModified?:number});
    readonly name:string;
    readonly lastModified:number;
}
type FormDataEntryValue = File | string;
declare class FormData implements Iterable<[string,FormDataEntryValue]> {
    append(name:string,value:Blob|string):void;
    append(name:string,value:Blob,filename?:string):void;
    set(name:string,value:Blob|string):void;
    set(name:string,value:Blob,filename?:string):void;
    get(name:string):FormDataEntryValue|null;
    getAll(name:string):FormDataEntryValue[];
    has(name:string):boolean;
    delete(name:string):void;
    forEach(fn:(value:FormDataEntryValue,name:string,parent:FormData)=>void,thisArg?:unknown):void;
    entries():IterableIterator<[string,FormDataEntryValue]>;
    keys():IterableIterator<string>;
    values():IterableIterator<FormDataEntryValue>;
    [Symbol.iterator]():IterableIterator<[string,FormDataEntryValue]>;
}
type BodyInit = string | Uint8Array | ArrayBuffer | Blob | FormData | URLSearchParams;
interface RequestInit {
    method?: string;
    headers?: HeadersInit;
    body?: BodyInit | ReadableStream<Uint8Array> | AsyncIterable<Uint8Array|string>;
    duplex?: "half";
    signal?: AbortSignal;
    redirect?: "follow" | "manual" | "error";
}
declare class Request {
    readonly duplex:"half";
    constructor(input: string | Request | URL, init?: RequestInit);
    readonly body: FetchBody|null;
    readonly bodyUsed:boolean;
    clone():Request;
    formData():Promise<FormData>;
    bytes():Promise<Uint8Array>;
    text():Promise<string>;
    json():Promise<any>;
    arrayBuffer():Promise<ArrayBuffer>;
    blob():Promise<Blob>;
    readonly method: string;
    readonly url: string;
    readonly headers: Headers;
    readonly signal: AbortSignal;
    readonly redirect: string;
}
// web-streams-polyfill v3.3.3 ponyfill declarations (web-streams-polyfill.LICENSE).
declare class ByteLengthQueuingStrategy implements QueuingStrategy<ArrayBufferView> {
    constructor(options: QueuingStrategyInit);
    readonly highWaterMark: number;
    readonly size: (chunk: ArrayBufferView) => number;
}
declare class CountQueuingStrategy implements QueuingStrategy<any> {
    constructor(options: QueuingStrategyInit);
    readonly highWaterMark: number;
    readonly size: (chunk: any) => 1;
}
interface QueuingStrategy<T = any> {
    highWaterMark?: number;
    size?: QueuingStrategySizeCallback<T>;
}
interface QueuingStrategyInit {
    highWaterMark: number;
}
type QueuingStrategySizeCallback<T = any> = (chunk: T) => number;
declare class ReadableByteStreamController {
    private constructor();
    readonly byobRequest: ReadableStreamBYOBRequest | null;
    readonly desiredSize: number | null;
    close(): void;
    enqueue(chunk: ArrayBufferView): void;
    error(e?: any): void;
}
declare class ReadableStream<R = any> implements AsyncIterable<R> {
    constructor(underlyingSource: UnderlyingByteSource, strategy?: {
        highWaterMark?: number;
        size?: undefined;
    });
    constructor(underlyingSource?: UnderlyingSource<R>, strategy?: QueuingStrategy<R>);
    readonly locked: boolean;
    cancel(reason?: any): Promise<void>;
    getReader({ mode }: {
        mode: 'byob';
    }): ReadableStreamBYOBReader;
    getReader(): ReadableStreamDefaultReader<R>;
    pipeThrough<RS extends ReadableStream>(transform: {
        readable: RS;
        writable: WritableStream<R>;
    }, options?: StreamPipeOptions): RS;
    pipeTo(destination: WritableStream<R>, options?: StreamPipeOptions): Promise<void>;
    tee(): [
        ReadableStream<R>,
        ReadableStream<R>
    ];
    values(options?: ReadableStreamIteratorOptions): ReadableStreamAsyncIterator<R>;
    [Symbol.asyncIterator](options?: ReadableStreamIteratorOptions): ReadableStreamAsyncIterator<R>;
    static from<R>(asyncIterable: Iterable<R> | AsyncIterable<R> | ReadableStreamLike<R>): ReadableStream<R>;
}
interface ReadableStreamAsyncIterator<R> extends AsyncIterableIterator<R> {
    next(): Promise<IteratorResult<R>>;
    return(value?: any): Promise<IteratorResult<any>>;
}
declare class ReadableStreamBYOBReader {
    constructor(stream: ReadableStream<Uint8Array>);
    readonly closed: Promise<undefined>;
    cancel(reason?: any): Promise<void>;
    read<T extends ArrayBufferView>(view: T, options?: ReadableStreamBYOBReaderReadOptions): Promise<ReadableStreamBYOBReadResult<T>>;
    releaseLock(): void;
}
interface ReadableStreamBYOBReaderReadOptions {
    min?: number;
}
type ReadableStreamBYOBReadResult<T extends ArrayBufferView> = {
    done: false;
    value: T;
} | {
    done: true;
    value: T | undefined;
};
declare class ReadableStreamBYOBRequest {
    private constructor();
    readonly view: ArrayBufferView | null;
    respond(bytesWritten: number): void;
    respondWithNewView(view: ArrayBufferView): void;
}
declare class ReadableStreamDefaultController<R> {
    private constructor();
    readonly desiredSize: number | null;
    close(): void;
    enqueue(chunk: R): void;
    error(e?: any): void;
}
declare class ReadableStreamDefaultReader<R = any> {
    constructor(stream: ReadableStream<R>);
    readonly closed: Promise<undefined>;
    cancel(reason?: any): Promise<void>;
    read(): Promise<ReadableStreamDefaultReadResult<R>>;
    releaseLock(): void;
}
interface ReadableStreamDefaultReaderLike<R = any> {
    readonly closed: Promise<undefined>;
    cancel(reason?: any): Promise<void>;
    read(): Promise<ReadableStreamDefaultReadResult<R>>;
    releaseLock(): void;
}
type ReadableStreamDefaultReadResult<T> = {
    done: false;
    value: T;
} | {
    done: true;
    value?: undefined;
};
interface ReadableStreamIteratorOptions {
    preventCancel?: boolean;
}
interface ReadableStreamLike<R = any> {
    readonly locked: boolean;
    getReader(): ReadableStreamDefaultReaderLike<R>;
}
interface ReadableWritablePair<R, W> {
    readable: ReadableStream<R>;
    writable: WritableStream<W>;
}
interface StreamPipeOptions {
    preventAbort?: boolean;
    preventCancel?: boolean;
    preventClose?: boolean;
    signal?: AbortSignal;
}
interface Transformer<I = any, O = any> {
    start?: TransformerStartCallback<O>;
    transform?: TransformerTransformCallback<I, O>;
    flush?: TransformerFlushCallback<O>;
    cancel?: TransformerCancelCallback;
    readableType?: undefined;
    writableType?: undefined;
}
type TransformerCancelCallback = (reason: any) => void | PromiseLike<void>;
type TransformerFlushCallback<O> = (controller: TransformStreamDefaultController<O>) => void | PromiseLike<void>;
type TransformerStartCallback<O> = (controller: TransformStreamDefaultController<O>) => void | PromiseLike<void>;
type TransformerTransformCallback<I, O> = (chunk: I, controller: TransformStreamDefaultController<O>) => void | PromiseLike<void>;
declare class TransformStream<I = any, O = any> {
    constructor(transformer?: Transformer<I, O>, writableStrategy?: QueuingStrategy<I>, readableStrategy?: QueuingStrategy<O>);
    readonly readable: ReadableStream<O>;
    readonly writable: WritableStream<I>;
}
declare class TransformStreamDefaultController<O> {
    private constructor();
    readonly desiredSize: number | null;
    enqueue(chunk: O): void;
    error(reason?: any): void;
    terminate(): void;
}
interface UnderlyingByteSource {
    start?: UnderlyingByteSourceStartCallback;
    pull?: UnderlyingByteSourcePullCallback;
    cancel?: UnderlyingSourceCancelCallback;
    type: 'bytes';
    autoAllocateChunkSize?: number;
}
type UnderlyingByteSourcePullCallback = (controller: ReadableByteStreamController) => void | PromiseLike<void>;
type UnderlyingByteSourceStartCallback = (controller: ReadableByteStreamController) => void | PromiseLike<void>;
interface UnderlyingSink<W = any> {
    start?: UnderlyingSinkStartCallback;
    write?: UnderlyingSinkWriteCallback<W>;
    close?: UnderlyingSinkCloseCallback;
    abort?: UnderlyingSinkAbortCallback;
    type?: undefined;
}
type UnderlyingSinkAbortCallback = (reason: any) => void | PromiseLike<void>;
type UnderlyingSinkCloseCallback = () => void | PromiseLike<void>;
type UnderlyingSinkStartCallback = (controller: WritableStreamDefaultController) => void | PromiseLike<void>;
type UnderlyingSinkWriteCallback<W> = (chunk: W, controller: WritableStreamDefaultController) => void | PromiseLike<void>;
interface UnderlyingSource<R = any> {
    start?: UnderlyingSourceStartCallback<R>;
    pull?: UnderlyingSourcePullCallback<R>;
    cancel?: UnderlyingSourceCancelCallback;
    type?: undefined;
}
type UnderlyingSourceCancelCallback = (reason: any) => void | PromiseLike<void>;
type UnderlyingSourcePullCallback<R> = (controller: ReadableStreamDefaultController<R>) => void | PromiseLike<void>;
type UnderlyingSourceStartCallback<R> = (controller: ReadableStreamDefaultController<R>) => void | PromiseLike<void>;
declare class WritableStream<W = any> {
    constructor(underlyingSink?: UnderlyingSink<W>, strategy?: QueuingStrategy<W>);
    readonly locked: boolean;
    abort(reason?: any): Promise<void>;
    close(): Promise<undefined>;
    getWriter(): WritableStreamDefaultWriter<W>;
}
declare class WritableStreamDefaultController<W = any> {
    private constructor();
    readonly abortReason: any;
    readonly signal: AbortSignal;
    error(e?: any): void;
}
declare class WritableStreamDefaultWriter<W = any> {
    constructor(stream: WritableStream<W>);
    readonly closed: Promise<undefined>;
    readonly desiredSize: number | null;
    readonly ready: Promise<undefined>;
    abort(reason?: any): Promise<void>;
    close(): Promise<void>;
    releaseLock(): void;
    write(chunk: W): Promise<void>;
}
declare class TextEncoderStream {
    readonly encoding:"utf-8";
    readonly readable:ReadableStream<Uint8Array>;
    readonly writable:WritableStream<string>;
}
declare class TextDecoderStream {
    constructor(label?:string,options?:{fatal?:boolean;ignoreBOM?:boolean});
    readonly encoding:string;
    readonly fatal:boolean;
    readonly ignoreBOM:boolean;
    readonly readable:ReadableStream<string>;
    readonly writable:WritableStream<ArrayBuffer|ArrayBufferView>;
}
type CompressionFormat="gzip"|"deflate"|"deflate-raw";
declare class CompressionStream {
    constructor(format:CompressionFormat);
    readonly readable:ReadableStream<Uint8Array>;
    readonly writable:WritableStream<ArrayBuffer|ArrayBufferView>;
}
declare class DecompressionStream {
    constructor(format:CompressionFormat);
    readonly readable:ReadableStream<Uint8Array>;
    readonly writable:WritableStream<ArrayBuffer|ArrayBufferView>;
}
declare module "node:stream/web" {
    export {CompressionStream,DecompressionStream,TextEncoderStream,TextDecoderStream};
    export {ByteLengthQueuingStrategy,
        CountQueuingStrategy,
        QueuingStrategy,
        QueuingStrategyInit,
        QueuingStrategySizeCallback,
        ReadableByteStreamController,
        ReadableStream,
        ReadableStreamAsyncIterator,
        ReadableStreamBYOBReader,
        ReadableStreamBYOBReaderReadOptions,
        ReadableStreamBYOBReadResult,
        ReadableStreamBYOBRequest,
        ReadableStreamDefaultController,
        ReadableStreamDefaultReader,
        ReadableStreamDefaultReaderLike,
        ReadableStreamDefaultReadResult,
        ReadableStreamIteratorOptions,
        ReadableStreamLike,
        ReadableWritablePair,
        StreamPipeOptions,
        Transformer,
        TransformerCancelCallback,
        TransformerFlushCallback,
        TransformerStartCallback,
        TransformerTransformCallback,
        TransformStream,
        TransformStreamDefaultController,
        UnderlyingByteSource,
        UnderlyingByteSourcePullCallback,
        UnderlyingByteSourceStartCallback,
        UnderlyingSink,
        UnderlyingSinkAbortCallback,
        UnderlyingSinkCloseCallback,
        UnderlyingSinkStartCallback,
        UnderlyingSinkWriteCallback,
        UnderlyingSource,
        UnderlyingSourceCancelCallback,
        UnderlyingSourcePullCallback,
        UnderlyingSourceStartCallback,
        WritableStream,
        WritableStreamDefaultController,
        WritableStreamDefaultWriter};
    const web:{ByteLengthQueuingStrategy:typeof ByteLengthQueuingStrategy,
        TextEncoderStream:typeof TextEncoderStream,
        TextDecoderStream:typeof TextDecoderStream,
        CompressionStream:typeof CompressionStream,
        DecompressionStream:typeof DecompressionStream,
        CountQueuingStrategy:typeof CountQueuingStrategy,
        ReadableByteStreamController:typeof ReadableByteStreamController,
        ReadableStream:typeof ReadableStream,
        ReadableStreamBYOBReader:typeof ReadableStreamBYOBReader,
        ReadableStreamBYOBRequest:typeof ReadableStreamBYOBRequest,
        ReadableStreamDefaultController:typeof ReadableStreamDefaultController,
        ReadableStreamDefaultReader:typeof ReadableStreamDefaultReader,
        TransformStream:typeof TransformStream,
        TransformStreamDefaultController:typeof TransformStreamDefaultController,
        WritableStream:typeof WritableStream,
        WritableStreamDefaultController:typeof WritableStreamDefaultController,
        WritableStreamDefaultWriter:typeof WritableStreamDefaultWriter};
    export default web;
}
declare module "stream/web" { export * from "node:stream/web"; export {default} from "node:stream/web"; }
type FetchBody=ReadableStream<Uint8Array>;
interface ResponseInit {status?:number; statusText?:string; headers?:HeadersInit}
type ResponseType="basic"|"default"|"error";
declare class Response {
    readonly body: FetchBody|null;
    constructor(body?: BodyInit|ReadableStream<Uint8Array>|null, init?: ResponseInit);
    static json(data:unknown,init?:ResponseInit):Response;
    static error():Response;
    static redirect(url:string|URL,status?:number):Response;
    clone():Response;
    readonly type:ResponseType;
    readonly status: number;
    readonly statusText: string;
    readonly ok: boolean;
    readonly url: string;
    readonly redirected: boolean;
    readonly headers: Headers;
    readonly bodyUsed: boolean;
    blob():Promise<Blob>;
    formData():Promise<FormData>;
    bytes(): Promise<Uint8Array>;
    arrayBuffer(): Promise<ArrayBuffer>;
    text(): Promise<string>;
    json(): Promise<any>;
}
declare function fetch(input: string | Request | URL, init?: RequestInit): Promise<Response>;
declare class URLSearchParams implements Iterable<[string,string]> {
    constructor(init?:string|Record<string,string>|Iterable<[string,string]>);
    readonly size:number;
    append(key:string,value:string):void;
    delete(key:string,value?:string):void;
    get(key:string):string|null;
    getAll(key:string):string[];
    has(key:string,value?:string):boolean;
    set(key:string,value:string):void;
    sort():void;
    forEach(fn:(value:string,key:string,params:URLSearchParams)=>void,thisArg?:unknown):void;
    keys():IterableIterator<string>;
    values():IterableIterator<string>;
    entries():IterableIterator<[string,string]>;
    [Symbol.iterator]():IterableIterator<[string,string]>;
    toString():string;
}
declare class URL {
    constructor(input:string|URL,base?:string|URL);
    static canParse(input:string|URL,base?:string|URL):boolean;
    protocol:string;
    hostname:string;
    port:string;
    pathname:string;
    search:string;
    hash:string;
    readonly host:string;
    readonly origin:string;
    readonly searchParams:URLSearchParams;
    readonly href:string;
    toString():string;
    toJSON():string;
}
type BufferEncoding = "utf8"|"utf-8"|"utf16le"|"utf-16le"|"ucs2"|"ucs-2"|"ascii"|"binary"|"latin1"|"base64"|"base64url"|"hex";
declare module "node:string_decoder" {
    export class StringDecoder {
        constructor(encoding?:BufferEncoding);
        readonly encoding:BufferEncoding;
        write(input:string|ArrayBufferView):string;
        end(input?:string|ArrayBufferView):string;
    }
    const decoder:{StringDecoder:typeof StringDecoder};
    export default decoder;
}
declare module "string_decoder" { export * from "node:string_decoder"; export {default} from "node:string_decoder"; }
declare module "node:querystring" {
    export type ParsedUrlQuery = Record<string, string | string[] | undefined>;
    type Primitive = string | number | bigint | boolean;
    export type ParsedUrlQueryInput = Record<string, Primitive | readonly Primitive[] | null | undefined>;
    export interface ParseOptions { maxKeys?: number; decodeURIComponent?: (text:string)=>string; }
    export interface StringifyOptions { encodeURIComponent?: (text:string)=>string; }
    export function parse(text:string, sep?:string, eq?:string, options?:ParseOptions):ParsedUrlQuery;
    export function stringify(obj?:ParsedUrlQueryInput, sep?:string, eq?:string, options?:StringifyOptions):string;
    export function escape(text:string):string;
    export function unescape(text:string):string;
    export function unescapeBuffer(text:string, decodeSpaces?:boolean):Buffer;
    export { parse as decode, stringify as encode };
    const querystring: {parse:typeof parse, decode:typeof parse, stringify:typeof stringify,
        encode:typeof stringify, escape:typeof escape, unescape:typeof unescape, unescapeBuffer:typeof unescapeBuffer};
    export default querystring;
}
declare module "querystring" { export * from "node:querystring"; export {default} from "node:querystring"; }
declare module "node:url" {
    export {URL, URLSearchParams};
    export function pathToFileURL(path:string):URL;
    export function fileURLToPath(input:string|URL):string;
    const url:{URL:typeof URL, URLSearchParams:typeof URLSearchParams,pathToFileURL:typeof pathToFileURL,fileURLToPath:typeof fileURLToPath};
    export default url;
}
declare module "url" { export * from "node:url"; export {default} from "node:url"; }
interface Buffer extends Uint8Array {
    indexOf(value:string|number|Uint8Array, offset?:number|BufferEncoding, end?:number|BufferEncoding, encoding?:BufferEncoding):number;
    lastIndexOf(value:string|number|Uint8Array, offset?:number|BufferEncoding, end?:number|BufferEncoding, encoding?:BufferEncoding):number;
    includes(value:string|number|Uint8Array, offset?:number|BufferEncoding, end?:number|BufferEncoding, encoding?:BufferEncoding):boolean;
    readBigUInt64LE(offset?:number):bigint;
    readBigUInt64BE(offset?:number):bigint;
    readBigUint64LE(offset?:number):bigint;
    readBigUint64BE(offset?:number):bigint;
    readBigInt64LE(offset?:number):bigint;
    readBigInt64BE(offset?:number):bigint;
    writeBigUInt64LE(value:bigint, offset?:number):number;
    writeBigUInt64BE(value:bigint, offset?:number):number;
    writeBigUint64LE(value:bigint, offset?:number):number;
    writeBigUint64BE(value:bigint, offset?:number):number;
    writeBigInt64LE(value:bigint, offset?:number):number;
    writeBigInt64BE(value:bigint, offset?:number):number;
    readUIntLE(offset:number, byteLength:number):number;
    readUInt32LE(offset?:number):number;
    readUInt16LE(offset?:number):number;
    readUInt8(offset?:number):number;
    readUIntBE(offset:number, byteLength:number):number;
    readUInt32BE(offset?:number):number;
    readUInt16BE(offset?:number):number;
    readUintLE(offset:number, byteLength:number):number;
    readUint32LE(offset?:number):number;
    readUint16LE(offset?:number):number;
    readUint8(offset?:number):number;
    readUintBE(offset:number, byteLength:number):number;
    readUint32BE(offset?:number):number;
    readUint16BE(offset?:number):number;
    readIntLE(offset:number, byteLength:number):number;
    readInt32LE(offset?:number):number;
    readInt16LE(offset?:number):number;
    readInt8(offset?:number):number;
    readIntBE(offset:number, byteLength:number):number;
    readInt32BE(offset?:number):number;
    readInt16BE(offset?:number):number;
    writeUIntLE(value:number, offset:number, byteLength:number):number;
    writeUInt32LE(value:number, offset?:number):number;
    writeUInt16LE(value:number, offset?:number):number;
    writeUInt8(value:number, offset?:number):number;
    writeUIntBE(value:number, offset:number, byteLength:number):number;
    writeUInt32BE(value:number, offset?:number):number;
    writeUInt16BE(value:number, offset?:number):number;
    writeUintLE(value:number, offset:number, byteLength:number):number;
    writeUint32LE(value:number, offset?:number):number;
    writeUint16LE(value:number, offset?:number):number;
    writeUint8(value:number, offset?:number):number;
    writeUintBE(value:number, offset:number, byteLength:number):number;
    writeUint32BE(value:number, offset?:number):number;
    writeUint16BE(value:number, offset?:number):number;
    writeIntLE(value:number, offset:number, byteLength:number):number;
    writeInt32LE(value:number, offset?:number):number;
    writeInt16LE(value:number, offset?:number):number;
    writeInt8(value:number, offset?:number):number;
    writeIntBE(value:number, offset:number, byteLength:number):number;
    writeInt32BE(value:number, offset?:number):number;
    writeInt16BE(value:number, offset?:number):number;
    readFloatLE(offset?:number):number;
    readFloatBE(offset?:number):number;
    readDoubleLE(offset?:number):number;
    readDoubleBE(offset?:number):number;
    writeFloatLE(value:number, offset?:number):number;
    writeFloatBE(value:number, offset?:number):number;
    writeDoubleLE(value:number, offset?:number):number;
    writeDoubleBE(value:number, offset?:number):number;
    write(string:string, encoding?:BufferEncoding):number;
    write(string:string, offset:number, encoding?:BufferEncoding):number;
    write(string:string, offset:number, length:number, encoding?:BufferEncoding):number;
    swap16():this;
    swap32():this;
    swap64():this;
    toString(encoding?: string, start?: number, end?: number): string;
    toJSON(): {type:"Buffer", data:number[]};
    compare(b:Uint8Array,targetStart?:number,targetEnd?:number,sourceStart?:number,sourceEnd?:number): number;
    equals(b:Uint8Array): boolean;
    fill(value:number|string|Uint8Array, start?:number|string, end?:number|string, encoding?:string): this;
    copy(target:Uint8Array, pos?:number, start?:number, end?:number): number;
    slice(start?:number,end?:number): Buffer;
    subarray(start?:number,end?:number): Buffer;
}
interface NodeCrypto {
    getRandomValues<T extends ArrayBufferView>(input:T):T;
    randomUUID():string;
    subtle:{digest(algorithm:string|{name:string}, data:ArrayBuffer|ArrayBufferView):Promise<ArrayBuffer>};
}
declare const crypto: NodeCrypto;
declare module "node:zlib" {
    import {Transform} from "node:stream";
    export interface ZlibOptions { level?: number; maxOutputLength?: number }
    type Input = string | ArrayBuffer | ArrayBufferView;
    type Callback = (err: Error | null, data: Buffer) => void;
    type Sync = (data: Input, options?: ZlibOptions) => Buffer;
    type Create = (options?: ZlibOptions) => Transform;
    interface Async {
        (data: Input, cb: Callback): void;
        (data: Input, options: ZlibOptions, cb: Callback): void;
    }
    export const gzip: Async, gzipSync: Sync, createGzip: Create;
    export const gunzip: Async, gunzipSync: Sync, createGunzip: Create;
    export const deflate: Async, deflateSync: Sync, createDeflate: Create;
    export const inflate: Async, inflateSync: Sync, createInflate: Create;
    export const deflateRaw: Async, deflateRawSync: Sync, createDeflateRaw: Create;
    export const inflateRaw: Async, inflateRawSync: Sync, createInflateRaw: Create;
    export const unzip: Async, unzipSync: Sync, createUnzip: Create;
    const zlib: {
        gzip: Async; gzipSync: Sync; createGzip: Create;
        gunzip: Async; gunzipSync: Sync; createGunzip: Create;
        deflate: Async; deflateSync: Sync; createDeflate: Create;
        inflate: Async; inflateSync: Sync; createInflate: Create;
        deflateRaw: Async; deflateRawSync: Sync; createDeflateRaw: Create;
        inflateRaw: Async; inflateRawSync: Sync; createInflateRaw: Create;
        unzip: Async; unzipSync: Sync; createUnzip: Create;
    };
    export default zlib;
}
declare module "zlib" { export * from "node:zlib"; export {default} from "node:zlib"; }
declare module "node:crypto" {
    type Binary = ArrayBuffer | ArrayBufferView;
    interface Digest {
        update(input:string|Binary,encoding?:string):this;
        digest():Buffer;
        digest(encoding:"buffer"):Buffer;
        digest(encoding:string):string;
    }
    export const webcrypto:NodeCrypto, subtle:NodeCrypto["subtle"];
    export const getRandomValues:NodeCrypto["getRandomValues"], randomUUID:NodeCrypto["randomUUID"];
    export function getHashes():string[];
    export function createHash(name:string):Digest;
    export function createHmac(name:string,key:string|Binary):Digest;
    export function timingSafeEqual(a:Binary,b:Binary):boolean;
    export function randomBytes(n:number):Buffer;
    export function randomBytes(n:number,callback:(err:Error|null,value:Buffer)=>void):void;
    const api:NodeCrypto & {createHash:typeof createHash,createHmac:typeof createHmac,getHashes:typeof getHashes,
        timingSafeEqual:typeof timingSafeEqual,randomBytes:typeof randomBytes,webcrypto:NodeCrypto};
    export default api;
}
declare module "crypto" { export * from "node:crypto"; export {default} from "node:crypto"; }
declare const Buffer: {
    from(value:string,encoding?:string): Buffer;
    from(value:ArrayBuffer,offset?:number,length?:number): Buffer;
    from(value:Uint8Array|number[]|{type:"Buffer",data:number[]}): Buffer;
    alloc(n:number,fill?:string|number|Uint8Array,encoding?:string): Buffer;
    allocUnsafe(n:number): Buffer;
    allocUnsafeSlow(n:number): Buffer;
    byteLength(value:string|ArrayBuffer|ArrayBufferView,encoding?:string): number;
    isBuffer(value:unknown): value is Buffer;
    isEncoding(value:string): boolean;
    compare(a:Uint8Array,b:Uint8Array): number;
    concat(list:Uint8Array[],total?:number): Buffer;
};
declare class TextEncoder {
    readonly encoding: string;
    encode(text?:string): Uint8Array;
    encodeInto(text:string,dest:Uint8Array): {read:number,written:number};
}
declare class TextDecoder {
    constructor(label?:string,options?:{fatal?:boolean,ignoreBOM?:boolean});
    readonly encoding: string;
    readonly fatal: boolean;
    readonly ignoreBOM: boolean;
    decode(input?:ArrayBuffer|ArrayBufferView,options?:{stream?:boolean}): string;
}
interface DOMExceptionConstants {
    readonly INDEX_SIZE_ERR:1;
    readonly DOMSTRING_SIZE_ERR:2;
    readonly HIERARCHY_REQUEST_ERR:3;
    readonly WRONG_DOCUMENT_ERR:4;
    readonly INVALID_CHARACTER_ERR:5;
    readonly NO_DATA_ALLOWED_ERR:6;
    readonly NO_MODIFICATION_ALLOWED_ERR:7;
    readonly NOT_FOUND_ERR:8;
    readonly NOT_SUPPORTED_ERR:9;
    readonly INUSE_ATTRIBUTE_ERR:10;
    readonly INVALID_STATE_ERR:11;
    readonly SYNTAX_ERR:12;
    readonly INVALID_MODIFICATION_ERR:13;
    readonly NAMESPACE_ERR:14;
    readonly INVALID_ACCESS_ERR:15;
    readonly VALIDATION_ERR:16;
    readonly TYPE_MISMATCH_ERR:17;
    readonly SECURITY_ERR:18;
    readonly NETWORK_ERR:19;
    readonly ABORT_ERR:20;
    readonly URL_MISMATCH_ERR:21;
    readonly QUOTA_EXCEEDED_ERR:22;
    readonly TIMEOUT_ERR:23;
    readonly INVALID_NODE_TYPE_ERR:24;
    readonly DATA_CLONE_ERR:25;
}
interface DOMException extends Error, DOMExceptionConstants {
    readonly code:number;
}
declare var DOMException: DOMExceptionConstants & {
    prototype:DOMException;
    new(message?:string,name?:string):DOMException;
};
declare function atob(input:string):string;
declare function btoa(input:string):string;
declare module "node:buffer" {
    export {Buffer,Blob,File,atob,btoa};
    type TextInput = ArrayBuffer | Uint8Array | Int8Array | Uint8ClampedArray |
        Uint16Array | Int16Array | Uint32Array | Int32Array | Float32Array |
        Float64Array | BigInt64Array | BigUint64Array;
    export function isAscii(input:TextInput):boolean;
    export function isUtf8(input:TextInput):boolean;
    const mod: {Buffer: typeof Buffer; Blob:typeof Blob; File:typeof File; atob:typeof atob; btoa:typeof btoa; isAscii:typeof isAscii; isUtf8:typeof isUtf8};
    export default mod;
}
declare module "node:process" {
    export const getBuiltinModule:typeof process.getBuiltinModule;
    export const stdin:typeof process.stdin, stdout:typeof process.stdout, stderr:typeof process.stderr;
    export const on:typeof process.on, once:typeof process.once, off:typeof process.off, exit:typeof process.exit;
    export const argv: typeof process.argv, cwd: typeof process.cwd, platform: typeof process.platform, arch: typeof process.arch, env: typeof process.env, hrtime: typeof process.hrtime, uptime: typeof process.uptime, nextTick: typeof process.nextTick;
    export const memoryUsage: typeof process.memoryUsage;
    export default process;
}
declare module "node:readline" {
    import {EventEmitter} from "node:events";
    export interface Input extends EventEmitter {pause():this;resume():this}
    type Done=(err?:Error|null)=>void;
    export interface Output {
        write(data:string|Uint8Array,callback?:Done):boolean;
        write(data:string,encoding:BufferEncoding,callback?:Done):boolean;
    }
    export interface ReadLineOptions {
        input:Input; output?:Output; terminal?:false; prompt?:string;
        signal?:AbortSignal; crlfDelay?:number;
    }
    export interface LineReader extends EventEmitter, AsyncIterable<string> {
        readonly terminal:false;
        readonly closed:boolean;
        readonly paused:boolean;
        setPrompt(prompt:string):void;
        getPrompt():string;
        prompt():void;
        write(data:string|Uint8Array):void;
        pause():this;
        resume():this;
        close():void;
        [Symbol.dispose]():void;
        [Symbol.asyncIterator]():AsyncIterableIterator<string>;
    }
    export interface Interface extends LineReader {
        question(query:string,cb:(answer:string)=>void):void;
        question(query:string,options:{signal?:AbortSignal},cb:(answer:string)=>void):void;
    }
    export const Interface:{new(options:ReadLineOptions):Interface;new(input:Input,output?:Output):Interface};
    export function createInterface(options:ReadLineOptions):Interface;
    export function createInterface(input:Input,output?:Output,completer?:undefined,terminal?:false):Interface;
    export function cursorTo(stream:Output,x:number,y?:number|Done,cb?:Done):boolean;
    export function moveCursor(stream:Output,dx:number,dy:number,cb?:Done):boolean;
    export function clearLine(stream:Output,dir:-1|0|1,cb?:Done):boolean;
    export function clearScreenDown(stream:Output,cb?:Done):boolean;
    export const promises:typeof import("node:readline/promises").default;
    const readline:{Interface:typeof Interface,createInterface:typeof createInterface,promises:typeof promises,
        cursorTo:typeof cursorTo,moveCursor:typeof moveCursor,clearLine:typeof clearLine,clearScreenDown:typeof clearScreenDown};
    export default readline;
}
declare module "node:readline/promises" {
    import type {LineReader,Input,Output,ReadLineOptions} from "node:readline";
    export interface Interface extends LineReader {
        question(query:string,options?:{signal?:AbortSignal}):Promise<string>;
    }
    export const Interface:{new(options:ReadLineOptions):Interface;new(input:Input,output?:Output):Interface};
    export function createInterface(options:ReadLineOptions):Interface;
    export function createInterface(input:Input,output?:Output,completer?:undefined,terminal?:false):Interface;
    export class Readline {
        constructor(stream:Output,options?:{autoCommit?:boolean});
        cursorTo(x:number,y?:number):this;
        moveCursor(dx:number,dy:number):this;
        clearLine(dir:-1|0|1):this;
        clearScreenDown():this;
        commit():Promise<void>;
        rollback():this;
    }
    const api:{Interface:typeof Interface,Readline:typeof Readline,createInterface:typeof createInterface};
    export default api;
}
declare module "readline" { export * from "node:readline"; export {default} from "node:readline"; }
declare module "readline/promises" { export * from "node:readline/promises"; export {default} from "node:readline/promises"; }
declare module "node:timers" {
    export const promises:typeof import("node:timers/promises").default;
    export {setTimeout,setInterval,setImmediate,clearTimeout,clearInterval,clearImmediate};
    const timers: {setTimeout:typeof setTimeout,setInterval:typeof setInterval,clearTimeout:typeof clearTimeout,
        clearInterval:typeof clearInterval,setImmediate:typeof setImmediate,clearImmediate:typeof clearImmediate,
        promises:typeof promises};
    export default timers;
}
declare module "node:test" {
    type Body = () => void | Promise<void>;
    export function test(name: string, fn: Body): void;
    export {test as default, test as it};
    export function describe(name: string, fn: () => void): void;
    export function beforeEach(fn: Body): void;
    export function afterEach(fn: Body): void;
}
declare module "test" { export * from "node:test"; export {default} from "node:test"; }
declare module "node:assert" {
    type Message = string | Error | ((actual:unknown, expected:unknown)=>string);
    type Expected = RegExp | Error | (new (...args:any[])=>Error) |
        ((error:any)=>boolean) | Record<string,unknown>;
    type AsyncBlock = Promise<unknown> | (()=>Promise<unknown>);
    export class AssertionError extends Error {
        constructor(options:{message?:string; actual?:unknown; expected?:unknown; operator?:string;
            stackStartFn?:Function; diff?:"simple"|"full"});
        code:"ERR_ASSERTION";
        actual:unknown;
        expected:unknown;
        operator:string;
        generatedMessage:boolean;
    }
    export function ok(value:unknown,message?:Message,...args:unknown[]): asserts value;
    export function fail(message?:string|Error):never;
    export function equal(actual:unknown,expected:unknown,message?:Message,...args:unknown[]):void;
    export const notEqual:typeof equal, deepEqual:typeof equal, notDeepEqual:typeof equal,
        notStrictEqual:typeof equal, notDeepStrictEqual:typeof equal, partialDeepStrictEqual:typeof equal;
    export function strictEqual<T>(actual:unknown,expected:T,message?:Message,...args:unknown[]):asserts actual is T;
    export const deepStrictEqual:typeof strictEqual;
    export function match(value:string,regexp:RegExp,message?:Message,...args:unknown[]):void;
    export const doesNotMatch:typeof match;
    export function throws(fn:()=>unknown,error?:Expected|string,message?:string|Error):void;
    export function rejects(block:AsyncBlock,error?:Expected|string,message?:string|Error):Promise<void>;
    export function doesNotThrow(fn:()=>unknown,error?:RegExp|Function|string,message?:string|Error):void;
    export function doesNotReject(block:AsyncBlock,error?:RegExp|Function|string,message?:string|Error):Promise<void>;
    export function ifError(error:unknown):asserts error is null|undefined;
    export class Assert {
        constructor(options?:{strict?:boolean; skipPrototype?:boolean; diff?:"simple"|"full"});
        AssertionError:typeof AssertionError;
        ok:typeof ok; fail:typeof fail;
        equal:typeof equal; notEqual:typeof notEqual;
        strictEqual:typeof strictEqual; notStrictEqual:typeof notStrictEqual;
        deepEqual:typeof deepEqual; notDeepEqual:typeof notDeepEqual;
        deepStrictEqual:typeof deepStrictEqual; notDeepStrictEqual:typeof notDeepStrictEqual;
        partialDeepStrictEqual:typeof partialDeepStrictEqual;
        match:typeof match; doesNotMatch:typeof doesNotMatch;
        throws:typeof throws; rejects:typeof rejects;
        doesNotThrow:typeof doesNotThrow; doesNotReject:typeof doesNotReject;
        ifError:typeof ifError;
    }
    interface API extends Assert {
        (value:unknown,message?:Message,...args:unknown[]):asserts value;
        Assert:typeof Assert;
        strict:Strict;
    }
    interface Strict extends API { equal:typeof strictEqual; deepEqual:typeof deepStrictEqual; }
    export const strict:Strict;
    const assert:API;
    export default assert;
}
declare module "assert" { export * from "node:assert"; export {default} from "node:assert"; }
declare module "node:assert/strict" {
    export * from "node:assert";
    export {strict as default,strictEqual as equal,deepStrictEqual as deepEqual} from "node:assert";
}
declare module "assert/strict" { export * from "node:assert/strict"; export {default} from "node:assert/strict"; }
declare module "node:util/types" {
    export function isArgumentsObject(value:unknown):value is IArguments;
    export function isArrayBuffer(value:unknown):value is ArrayBuffer;
    export function isAsyncFunction(value:unknown):value is Function;
    export function isBigIntObject(value:unknown):value is BigInt;
    export function isBooleanObject(value:unknown):value is Boolean;
    export function isDate(value:unknown):value is Date;
    export function isGeneratorFunction(value:unknown):value is Function;
    export function isGeneratorObject(value:unknown):value is object;
    export function isMap(value:unknown):value is Map<unknown,unknown>;
    export function isMapIterator(value:unknown):value is MapIterator<[unknown,unknown]>;
    export function isModuleNamespaceObject(value:unknown):value is object;
    export function isNativeError(value:unknown):value is Error;
    export function isNumberObject(value:unknown):value is Number;
    export function isPromise(value:unknown):value is Promise<unknown>;
    export function isProxy(value:unknown):value is object;
    export function isRegExp(value:unknown):value is RegExp;
    export function isSet(value:unknown):value is Set<unknown>;
    export function isSetIterator(value:unknown):value is SetIterator<unknown>;
    export function isSharedArrayBuffer(value:unknown):boolean;
    export function isStringObject(value:unknown):value is String;
    export function isSymbolObject(value:unknown):value is Symbol;
    export function isWeakMap(value:unknown):value is WeakMap<object,unknown>;
    export function isWeakSet(value:unknown):value is WeakSet<object>;
    export function isAnyArrayBuffer(value:unknown):value is ArrayBufferLike;
    export function isBoxedPrimitive(value:unknown):value is object;
    export function isArrayBufferView(value:unknown):value is ArrayBufferView;
    export function isDataView(value:unknown):value is DataView;
    export function isTypedArray(value:unknown):value is ArrayBufferView;
    export function isUint8Array(value:unknown):value is Uint8Array;
    export function isUint8ClampedArray(value:unknown):value is Uint8ClampedArray;
    export function isUint16Array(value:unknown):value is Uint16Array;
    export function isUint32Array(value:unknown):value is Uint32Array;
    export function isInt8Array(value:unknown):value is Int8Array;
    export function isInt16Array(value:unknown):value is Int16Array;
    export function isInt32Array(value:unknown):value is Int32Array;
    export function isFloat16Array(value:unknown):value is ArrayBufferView;
    export function isFloat32Array(value:unknown):value is Float32Array;
    export function isFloat64Array(value:unknown):value is Float64Array;
    export function isBigInt64Array(value:unknown):value is BigInt64Array;
    export function isBigUint64Array(value:unknown):value is BigUint64Array;
    export function isExternal(value:unknown):boolean;
    export function isKeyObject(value:unknown):boolean;
    export function isCryptoKey(value:unknown):boolean;
    const types: {
        isArgumentsObject:typeof isArgumentsObject;
        isArrayBuffer:typeof isArrayBuffer;
        isAsyncFunction:typeof isAsyncFunction;
        isBigIntObject:typeof isBigIntObject;
        isBooleanObject:typeof isBooleanObject;
        isDate:typeof isDate;
        isGeneratorFunction:typeof isGeneratorFunction;
        isGeneratorObject:typeof isGeneratorObject;
        isMap:typeof isMap;
        isMapIterator:typeof isMapIterator;
        isModuleNamespaceObject:typeof isModuleNamespaceObject;
        isNativeError:typeof isNativeError;
        isNumberObject:typeof isNumberObject;
        isPromise:typeof isPromise;
        isProxy:typeof isProxy;
        isRegExp:typeof isRegExp;
        isSet:typeof isSet;
        isSetIterator:typeof isSetIterator;
        isSharedArrayBuffer:typeof isSharedArrayBuffer;
        isStringObject:typeof isStringObject;
        isSymbolObject:typeof isSymbolObject;
        isWeakMap:typeof isWeakMap;
        isWeakSet:typeof isWeakSet;
        isAnyArrayBuffer:typeof isAnyArrayBuffer;
        isBoxedPrimitive:typeof isBoxedPrimitive;
        isArrayBufferView:typeof isArrayBufferView;
        isDataView:typeof isDataView;
        isTypedArray:typeof isTypedArray;
        isUint8Array:typeof isUint8Array;
        isUint8ClampedArray:typeof isUint8ClampedArray;
        isUint16Array:typeof isUint16Array;
        isUint32Array:typeof isUint32Array;
        isInt8Array:typeof isInt8Array;
        isInt16Array:typeof isInt16Array;
        isInt32Array:typeof isInt32Array;
        isFloat16Array:typeof isFloat16Array;
        isFloat32Array:typeof isFloat32Array;
        isFloat64Array:typeof isFloat64Array;
        isBigInt64Array:typeof isBigInt64Array;
        isBigUint64Array:typeof isBigUint64Array;
        isExternal:typeof isExternal;
        isKeyObject:typeof isKeyObject;
        isCryptoKey:typeof isCryptoKey;
    };
    export default types;
}
declare module "util/types" { export * from "node:util/types"; export {default} from "node:util/types"; }
declare module "node:util" {
    /* parseArgs and diagnostics_channel declarations adapted from @types/node 25.6.0.
    MIT License

    Copyright (c) Microsoft Corporation.

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE
    */
    export function parseArgs<T extends ParseArgsConfig>(config?: T): ParsedResults<T>;
    export type ParseArgsOptionsType = "boolean" | "string";
    export interface ParseArgsOptionDescriptor {
        type: ParseArgsOptionsType;
        multiple?: boolean | undefined;
        short?: string | undefined;
        default?: string | boolean | string[] | boolean[] | undefined;
    }
    export interface ParseArgsOptionsConfig {
        [longOption: string]: ParseArgsOptionDescriptor;
    }
    export interface ParseArgsConfig {
        args?: readonly string[] | undefined;
        options?: ParseArgsOptionsConfig | undefined;
        strict?: boolean | undefined;
        allowPositionals?: boolean | undefined;
        allowNegative?: boolean | undefined;
        tokens?: boolean | undefined;
    }
    type IfDefaultsTrue<T, IfTrue, IfFalse> = T extends true ? IfTrue
        : T extends false ? IfFalse
        : IfTrue;
    type IfDefaultsFalse<T, IfTrue, IfFalse> = T extends false ? IfFalse
        : T extends true ? IfTrue
        : IfFalse;
    type ExtractOptionValue<T extends ParseArgsConfig, O extends ParseArgsOptionDescriptor> = IfDefaultsTrue<
        T["strict"],
        O["type"] extends "string" ? string : O["type"] extends "boolean" ? boolean : string | boolean,
        string | boolean
    >;
    type ApplyOptionalModifiers<O extends ParseArgsOptionsConfig, V extends Record<keyof O, unknown>> = (
        & { -readonly [LongOption in keyof O]?: V[LongOption] }
        & { [LongOption in keyof O as O[LongOption]["default"] extends {} ? LongOption : never]: V[LongOption] }
    ) extends infer P ? { [K in keyof P]: P[K] } : never; // resolve intersection to object
    type ParsedValues<T extends ParseArgsConfig> =
        & IfDefaultsTrue<T["strict"], unknown, { [longOption: string]: undefined | string | boolean }>
        & (T["options"] extends ParseArgsOptionsConfig ? ApplyOptionalModifiers<
                T["options"],
                {
                    [LongOption in keyof T["options"]]: IfDefaultsFalse<
                        T["options"][LongOption]["multiple"],
                        Array<ExtractOptionValue<T, T["options"][LongOption]>>,
                        ExtractOptionValue<T, T["options"][LongOption]>
                    >;
                }
            >
            : {});
    type ParsedPositionals<T extends ParseArgsConfig> = IfDefaultsTrue<
        T["strict"],
        IfDefaultsFalse<T["allowPositionals"], string[], []>,
        IfDefaultsTrue<T["allowPositionals"], string[], []>
    >;
    type PreciseTokenForOptions<
        K extends string,
        O extends ParseArgsOptionDescriptor,
    > = O["type"] extends "string" ? {
            kind: "option";
            index: number;
            name: K;
            rawName: string;
            value: string;
            inlineValue: boolean;
        }
        : O["type"] extends "boolean" ? {
                kind: "option";
                index: number;
                name: K;
                rawName: string;
                value: undefined;
                inlineValue: undefined;
            }
        : OptionToken & { name: K };
    type TokenForOptions<
        T extends ParseArgsConfig,
        K extends keyof T["options"] = keyof T["options"],
    > = K extends unknown
        ? T["options"] extends ParseArgsOptionsConfig ? PreciseTokenForOptions<K & string, T["options"][K]>
        : OptionToken
        : never;
    type ParsedOptionToken<T extends ParseArgsConfig> = IfDefaultsTrue<T["strict"], TokenForOptions<T>, OptionToken>;
    type ParsedPositionalToken<T extends ParseArgsConfig> = IfDefaultsTrue<
        T["strict"],
        IfDefaultsFalse<T["allowPositionals"], { kind: "positional"; index: number; value: string }, never>,
        IfDefaultsTrue<T["allowPositionals"], { kind: "positional"; index: number; value: string }, never>
    >;
    type ParsedTokens<T extends ParseArgsConfig> = Array<
        ParsedOptionToken<T> | ParsedPositionalToken<T> | { kind: "option-terminator"; index: number }
    >;
    type PreciseParsedResults<T extends ParseArgsConfig> = IfDefaultsFalse<
        T["tokens"],
        {
            values: ParsedValues<T>;
            positionals: ParsedPositionals<T>;
            tokens: ParsedTokens<T>;
        },
        {
            values: ParsedValues<T>;
            positionals: ParsedPositionals<T>;
        }
    >;
    type OptionToken =
        | { kind: "option"; index: number; name: string; rawName: string; value: string; inlineValue: boolean }
        | {
            kind: "option";
            index: number;
            name: string;
            rawName: string;
            value: undefined;
            inlineValue: undefined;
        };
    type Token =
        | OptionToken
        | { kind: "positional"; index: number; value: string }
        | { kind: "option-terminator"; index: number };
    type ParsedResults<T extends ParseArgsConfig> = ParseArgsConfig extends T ? {
            values: {
                [longOption: string]: undefined | string | boolean | Array<string | boolean>;
            };
            positionals: string[];
            tokens?: Token[];
        }
        : PreciseParsedResults<T>;
    import types from "node:util/types";
    export {types};
    export function isDeepStrictEqual(a:unknown,b:unknown,skipPrototype?:boolean):boolean;
    export {TextEncoder,TextDecoder};
    export namespace promisify { const custom:unique symbol; }
    export function promisify<T extends Function>(fn:Function & {[promisify.custom]:T}):T;
    export function promisify<A extends any[],T>(fn:(...args:[...A,(error:any,value:T)=>void])=>void):(...args:A)=>Promise<T>;
    export function promisify(fn:Function): (...args:any[])=>Promise<any>;
    export function callbackify<A extends any[],T>(fn:(...args:A)=>Promise<T>):(...args:[...A,(error:Error|null,value:T)=>void])=>void;
    export function callbackify(fn:Function): (...args:any[])=>void;
    export interface InspectOptions {depth?:number|null;numericSeparator?:boolean;showHidden?:boolean}
    export function inspect(value:any,options?:InspectOptions):string;
    export function format(...args:any[]):string;
    export function formatWithOptions(options:InspectOptions,...args:any[]):string;
    const util: {parseArgs:typeof parseArgs,types:typeof types,isDeepStrictEqual:typeof isDeepStrictEqual,TextEncoder:typeof TextEncoder,TextDecoder:typeof TextDecoder,promisify:typeof promisify,callbackify:typeof callbackify,inspect:typeof inspect,format:typeof format,formatWithOptions:typeof formatWithOptions};
    export default util;
}
interface SymbolConstructor {readonly dispose:unique symbol; readonly asyncDispose:unique symbol}
interface Disposable { [Symbol.dispose]():void; }
interface AsyncDisposable { [Symbol.asyncDispose]():PromiseLike<void>; }
declare module "node:events" {
    type Listener = (...args:any[])=>void;
    type Key = string | symbol;
    type Source = EventEmitter | EventTarget;
    interface EventOptions {signal?:AbortSignal;close?:Key[];highWaterMark?:number;lowWaterMark?:number}
    export const errorMonitor:symbol, captureRejectionSymbol:symbol;
    export class EventEmitter {
        constructor(options?:{captureRejections?:boolean});
        static defaultMaxListeners:number;
        static captureRejections:boolean;
        static errorMonitor:symbol;
        static captureRejectionSymbol:symbol;
        static on:typeof on;
        static once:typeof once;
        static getEventListeners:typeof getEventListeners;
        static getMaxListeners:typeof getMaxListeners;
        static setMaxListeners:typeof setMaxListeners;
        static listenerCount:typeof listenerCount;
        static addAbortListener:typeof addAbortListener;
        getMaxListeners():number;
        setMaxListeners(n:number):this;
        on(name:Key,fn:Listener):this;
        off(name:Key,fn:Listener):this;
        once(name:Key,fn:Listener):this;
        prependListener(name:Key,fn:Listener):this;
        prependOnceListener(name:Key,fn:Listener):this;
        addListener(name:Key,fn:Listener):this;
        removeListener(name:Key,fn:Listener):this;
        removeAllListeners(name?:Key):this;
        eventNames():Key[];
        emit(name:Key,...args:any[]):boolean;
        listenerCount(name:Key,fn?:Listener):number;
        listeners(name:Key):Listener[];
        rawListeners(name:Key):Listener[];
    }
    export function once(emitter:Source,name:Key,options?:{signal?:AbortSignal}):Promise<any[]>;
    export function on(emitter:Source,name:Key,options?:EventOptions):AsyncIterableIterator<any[]>;
    export function getEventListeners(emitter:Source,name:Key):Listener[];
    export function addAbortListener(signal:AbortSignal,listener:()=>void):{[Symbol.dispose]():void};
    export function listenerCount(emitter:Source,name:Key):number;
    export function getMaxListeners(emitter:Source):number;
    export function setMaxListeners(n?:number,...targets:Source[]):void;
    export default EventEmitter;
}
declare module "node:os" {
    export const EOL:string;
    export function arch():string;
    export function platform():string;
    export function type():string;
    export function endianness():string;
    export function tmpdir():string;
    export function homedir():string;
    export function freemem():number;
    export function totalmem():number;
    export function uptime():number;
    export function availableParallelism():number;
    const os:{EOL:string,arch:typeof arch,platform:typeof platform,type:typeof type,endianness:typeof endianness,tmpdir:typeof tmpdir,homedir:typeof homedir,freemem:typeof freemem,totalmem:typeof totalmem,uptime:typeof uptime,availableParallelism:typeof availableParallelism};
    export default os;
}
declare module "node:path" {
    export const sep:string, delimiter:string;
    export function isAbsolute(path:string):boolean;
    export function join(...parts:string[]):string;
    export function resolve(...parts:string[]):string;
    export function relative(from:string,to:string):string;
    export function normalize(path:string):string;
    export function dirname(path:string):string;
    export function basename(path:string,suffix?:string):string;
    export function toNamespacedPath(path:string):string;
    export function extname(path:string):string;
    interface ParsedPath {root:string,dir:string,base:string,ext:string,name:string}
    export function parse(path:string):ParsedPath;
    export function format(path:Partial<ParsedPath>):string;
    interface Path {sep:string,delimiter:string,isAbsolute:typeof isAbsolute,join:typeof join,resolve:typeof resolve,normalize:typeof normalize,relative:typeof relative,dirname:typeof dirname,basename:typeof basename,extname:typeof extname,parse:typeof parse,format:typeof format,toNamespacedPath:typeof toNamespacedPath,posix:Path}
    export const posix:Path;
    export default posix;
}
declare module "node:stream" {
    import {EventEmitter} from "node:events";
    type Chunk = Uint8Array | string;
    type Done<T=Chunk> = (error?:Error|null, result?:T)=>void;
    interface StreamOptions {objectMode?:boolean;highWaterMark?:number;signal?:AbortSignal;defaultEncoding?:BufferEncoding}
    export function isReadable(stream:unknown):boolean|null;
    export function isWritable(stream:unknown):boolean|null;
    export function isDisturbed(stream:unknown):boolean;
    export function isErrored(stream:unknown):boolean;
    export function getDefaultHighWaterMark(objectMode:boolean):number;
    export function setDefaultHighWaterMark(objectMode:boolean,value:number):void;
    type WriteBatch<T>={chunk:T;encoding:string|undefined}[];
    export interface ReadableOptions<T=Chunk> extends StreamOptions {
        encoding?:BufferEncoding|null;
        autoDestroy?:boolean;
        read?:(this:Readable<T>,size:number)=>void;
        destroy?:(this:Readable<T>,err:Error|undefined,done:Done)=>void;
    }
    export interface ReadableOperatorOptions {
        signal?:AbortSignal;
        concurrency?:number;
        highWaterMark?:number;
    }
    type OperatorContext = {signal:AbortSignal};
    type Operator<T,U> = (value:T,context:OperatorContext)=>U|PromiseLike<U>;
    type Reducer<T,U> = (accumulator:U,value:T,context:OperatorContext)=>U|PromiseLike<U>;
    export class Readable<T=Chunk> extends EventEmitter implements AsyncIterable<T> {
        static isReadable:typeof isReadable;
        static isWritable:typeof isWritable;
        static isErrored:typeof isErrored;
        static isDisturbed:typeof isDisturbed;
        static getDefaultHighWaterMark:typeof getDefaultHighWaterMark;
        static setDefaultHighWaterMark:typeof setDefaultHighWaterMark;
        readonly readableDidRead:boolean;
        readonly readableAborted:boolean;
        readonly errored:Error|null;
        constructor(options?:ReadableOptions<T>);
        readonly readableEncoding:BufferEncoding|null;
        setEncoding(name:BufferEncoding|null):this;
        read(size?:number):T|null;
        readonly readable:boolean;
        readonly readableLength:number;
        _read(size:number):void;
        push(value:T|null,encoding?:BufferEncoding):boolean;
        unshift(value:T|null,encoding?:BufferEncoding):boolean;
        iterator(options?:{destroyOnReturn?:boolean}):AsyncIterableIterator<T>;
        map<U>(fn:Operator<T,U>,options?:ReadableOperatorOptions):Readable<U>;
        flatMap<U>(fn:Operator<T,Iterable<U>|AsyncIterable<U>>,options?:ReadableOperatorOptions):Readable<U>;
        filter<S extends T>(fn:(value:T,context:OperatorContext)=>value is S,options?:ReadableOperatorOptions):Readable<S>;
        filter(fn:Operator<T,unknown>,options?:ReadableOperatorOptions):Readable<T>;
        drop(count:number,options?:{signal?:AbortSignal}):Readable<T>;
        take(count:number,options?:{signal?:AbortSignal}):Readable<T>;
        toArray(options?:{signal?:AbortSignal}):Promise<T[]>;
        forEach(fn:Operator<T,unknown>,options?:ReadableOperatorOptions):Promise<void>;
        some(fn:Operator<T,unknown>,options?:ReadableOperatorOptions):Promise<boolean>;
        every(fn:Operator<T,unknown>,options?:ReadableOperatorOptions):Promise<boolean>;
        find<S extends T>(fn:(value:T,context:OperatorContext)=>value is S,options?:ReadableOperatorOptions):Promise<S|undefined>;
        find(fn:Operator<T,unknown>,options?:ReadableOperatorOptions):Promise<T|undefined>;
        reduce(fn:Reducer<T,T>):Promise<T>;
        reduce<U>(fn:Reducer<T,U>,initial:U,options?:{signal?:AbortSignal}):Promise<U>;
        readonly readableObjectMode:boolean;
        readonly readableHighWaterMark:number;
        readonly readableEnded:boolean;
        readonly closed:boolean;
        static from(source:Iterable<Chunk>|AsyncIterable<Chunk>|Chunk,options:StreamOptions & {encoding:BufferEncoding}):Readable<string>;
        static from(source:Iterable<Chunk>|AsyncIterable<Chunk>|Chunk,options:StreamOptions & {objectMode:false}):Readable<Buffer>;
        static from<U extends Chunk>(source:U,options?:StreamOptions):Readable<U>;
        static from<U>(source:Iterable<U>|AsyncIterable<U>,options?:StreamOptions):Readable<U>;
        static fromWeb<I,O>(this:typeof Duplex,pair:ReadableWritablePair<O,I>,options?:StreamOptions & {allowHalfOpen?:boolean;decodeStrings?:boolean;encoding?:BufferEncoding}):Duplex<I,O>;
        static fromWeb(source:FetchBody,options:StreamOptions & {encoding:BufferEncoding}):Readable<string>;
        static fromWeb(source:FetchBody,options?:StreamOptions):Readable<Uint8Array>;
        static fromWeb<U>(source:ReadableStream<U>,options:StreamOptions & {objectMode:true}):Readable<U>;
        static toWeb<I,O>(this:typeof Duplex,source:Duplex<I,O>,options?:{readableType?:"bytes"}):ReadableWritablePair<O,I>;
        static toWeb<U>(source:Readable<U>,options:{type:"bytes"}):ReadableStream<Uint8Array>;
        static toWeb<U>(source:Readable<U>,options?:{strategy?:QueuingStrategy<U>}):ReadableStream<U>;
        [Symbol.asyncIterator]():AsyncIterator<T>;
        isPaused():boolean;
        destroyed:boolean;
        pause():this;
        resume():this;
        destroy(error?:Error):this;
        pipe<D extends Writable<any>|Duplex<any,any>>(dest:D,options?:{end?:boolean}):D;
        unpipe(dest?:Writable<any>|Duplex<any,any>):this;
    }
    export class Writable<T=Uint8Array> extends EventEmitter {
        static toWeb<U>(dest:Writable<U>|Duplex<U,any>):WritableStream<U>;
        static fromWeb<U>(sink:WritableStream<U>,options?:StreamOptions & {decodeStrings?:boolean}):Writable<U>;
        static isReadable:typeof isReadable;
        static isWritable:typeof isWritable;
        static isErrored:typeof isErrored;
        static isDisturbed:typeof isDisturbed;
        static getDefaultHighWaterMark:typeof getDefaultHighWaterMark;
        static setDefaultHighWaterMark:typeof setDefaultHighWaterMark;
        constructor(options?:StreamOptions & {
            decodeStrings?:boolean;
            write?:(this:Writable<T>,chunk:T,encoding:string|undefined,done:Done)=>void;
            writev?:(this:Writable<T>,chunks:WriteBatch<T>,done:Done)=>void;
            final?:(this:Writable<T>,done:Done)=>void;
        });
        readonly writable:boolean;
        readonly writableAborted:boolean;
        readonly writableCorked:number;
        readonly errored:Error|null;
        cork():void;
        uncork():void;
        readonly writableObjectMode:boolean;
        readonly closed:boolean;
        readonly writableNeedDrain:boolean;
        readonly writableHighWaterMark:number;
        writableLength:number;
        writableEnded:boolean;
        writableFinished:boolean;
        destroyed:boolean;
        setDefaultEncoding(encoding:BufferEncoding):this;
        write(chunk:string,encoding:BufferEncoding,callback?:Done):boolean;
        write(chunk:T|string,callback?:Done):boolean;
        end(chunk:string,encoding:BufferEncoding,callback?:()=>void):this;
        end(chunk?:T|string,callback?:()=>void):this;
        destroy(error?:Error):this;
    }
    export interface DuplexOptions<I=Uint8Array,O=Chunk> extends StreamOptions {
        decodeStrings?:boolean;
        encoding?:BufferEncoding|null;
        allowHalfOpen?:boolean;autoDestroy?:boolean;defaultEncoding?:BufferEncoding;
        readableObjectMode?:boolean;writableObjectMode?:boolean;
        readableHighWaterMark?:number;writableHighWaterMark?:number;
        read?:(this:Duplex<I,O>,size:number)=>void;
        write?:(this:Duplex<I,O>,chunk:I,encoding:string|undefined,done:Done)=>void;
        writev?:(this:Duplex<I,O>,chunks:WriteBatch<I>,done:Done)=>void;
        final?:(this:Duplex<I,O>,done:Done)=>void;
        destroy?:(this:Duplex<I,O>,err:Error|undefined,done:Done)=>void;
    }
    export class Duplex<I=Uint8Array,O=Chunk> extends Readable<O> {
        readonly writableCorked:number;
        readonly writableAborted:boolean;
        cork():void;
        uncork():void;
        constructor(options?:DuplexOptions<I,O>);
        allowHalfOpen:boolean;
        readonly readable:boolean;
        readonly writable:boolean;
        readonly writableObjectMode:boolean;
        readonly writableNeedDrain:boolean;
        readonly readableLength:number;
        iterator(options?:{destroyOnReturn?:boolean}):AsyncIterableIterator<O>;
        _read(size:number):void;
        readonly writableHighWaterMark:number;
        readonly writableLength:number;
        readonly writableEnded:boolean;
        readonly writableFinished:boolean;
        setDefaultEncoding(encoding:BufferEncoding):this;
        write(chunk:string,encoding:BufferEncoding,callback?:Done):boolean;
        write(chunk:I|string,callback?:Done):boolean;
        end(chunk:string,encoding:BufferEncoding,callback?:()=>void):this;
        end(chunk?:I|string,callback?:()=>void):this;
        push(chunk:O|null,encoding?:BufferEncoding):boolean;
    }
    export class Transform<I=Uint8Array,O=Chunk> extends Duplex<I,O> {
        constructor(options?:DuplexOptions<I,O> & {
            transform?:(this:Transform<I,O>,chunk:I,encoding:string|undefined,done:Done<O>)=>void;
            flush?:(this:Transform<I,O>,done:Done<O>)=>void;
        });
    }
    export class PassThrough<T=Chunk> extends Transform<T,T> {}
    export function addAbortSignal<T extends ObservableStream>(signal:AbortSignal,stream:T):T;
    export interface FinishedOptions {signal?:AbortSignal;readable?:boolean;writable?:boolean}
    export type ObservableStream=Readable<any>|Writable<any>|ReadableStream<any>|WritableStream<any>;
    export function finished(stream:ObservableStream,callback:(err?:Error)=>void):()=>void;
    export function finished(stream:ObservableStream,options:FinishedOptions,callback:(err?:Error)=>void):()=>void;
    export function pipeline<T>(source:Iterable<T>|AsyncIterable<T>,dest:WritableStream<T>,callback:(err?:Error|null)=>void):WritableStream<T>;
    export function pipeline<I,O>(source:Iterable<I>|AsyncIterable<I>,transform:TransformStream<I,O>,dest:WritableStream<O>,callback:(err?:Error|null)=>void):WritableStream<O>;
    export function pipeline(...steps:any[]):Writable;
    const stream:{Readable:typeof Readable,Writable:typeof Writable,Duplex:typeof Duplex,Transform:typeof Transform,PassThrough:typeof PassThrough,pipeline:typeof pipeline,addAbortSignal:typeof addAbortSignal,finished:typeof finished,
        isReadable:typeof isReadable,
        isWritable:typeof isWritable,
        isErrored:typeof isErrored,
        isDisturbed:typeof isDisturbed,
        getDefaultHighWaterMark:typeof getDefaultHighWaterMark,
        setDefaultHighWaterMark:typeof setDefaultHighWaterMark};
    export default stream;
}
declare module "node:stream/consumers" {
    type Source = AsyncIterable<BlobPart> | Iterable<BlobPart>;
    export function arrayBuffer(stream:Source):Promise<ArrayBuffer>;
    export function blob(stream:Source):Promise<Blob>;
    export function buffer(stream:Source):Promise<Buffer>;
    export function bytes(stream:Source):Promise<Uint8Array>;
    export function text(stream:AsyncIterable<string|ArrayBuffer|ArrayBufferView> | Iterable<string|ArrayBuffer|ArrayBufferView>):Promise<string>;
    export function json(stream:Parameters<typeof text>[0]):Promise<any>;
    const consumers: {arrayBuffer:typeof arrayBuffer; blob:typeof blob; buffer:typeof buffer;
        bytes:typeof bytes; text:typeof text; json:typeof json};
    export default consumers;
}
declare module "node:stream/promises" {
    import {Readable,Writable} from "node:stream";
    type Chunk = Uint8Array|string;
    type Source = Iterable<Chunk>|AsyncIterable<Chunk>;
    type Options = {signal?:AbortSignal,end?:boolean};
    export function pipeline<T>(source:Source,dest:(chunks:Source,options:{signal:AbortSignal})=>Promise<T>,options?:Options):Promise<T>;
    export function pipeline(source:Source,dest:Writable,options?:Options):Promise<void>;
    export function pipeline(...steps:any[]):Promise<void>;
    export function pipeline<T>(source:Iterable<T>|AsyncIterable<T>,dest:WritableStream<T>,options?:Options):Promise<void>;
    export function pipeline<I,O>(source:Iterable<I>|AsyncIterable<I>,transform:TransformStream<I,O>,dest:WritableStream<O>,options?:Options):Promise<void>;
    export function finished(stream:import("node:stream").ObservableStream,options?:import("node:stream").FinishedOptions):Promise<void>;
    const promises:{pipeline:typeof pipeline,finished:typeof finished};
    export default promises;
}
declare module "timers/promises" { export * from "node:timers/promises"; export {default} from "node:timers/promises"; }
declare module "timers" { export * from "node:timers"; export {default} from "node:timers"; }
declare module "process" { export * from "node:process"; export {default} from "node:process"; }
declare module "net" { export * from "node:net"; export {default} from "node:net"; }
declare module "dns/promises" { export * from "node:dns/promises"; export {default} from "node:dns/promises"; }
declare module "tls" { export * from "node:tls"; export {default} from "node:tls"; }
declare module "http" { export * from "node:http"; export {default} from "node:http"; }
declare module "https" { export * from "node:https"; export {default} from "node:https"; }
declare module "fs/promises" { export * from "node:fs/promises"; export {default} from "node:fs/promises"; }
declare module "fs" { export * from "node:fs"; export {default} from "node:fs"; }
declare module "buffer" { export * from "node:buffer"; export {default} from "node:buffer"; }
declare module "events" { export * from "node:events"; export {default} from "node:events"; }
declare module "path" { export * from "node:path"; export {default} from "node:path"; }
declare module "path/posix" { export * from "node:path"; export {default} from "node:path"; }
declare module "node:path/posix" { export * from "node:path"; export {default} from "node:path"; }
declare module "os" { export * from "node:os"; export {default} from "node:os"; }
declare module "util" { export * from "node:util"; export {default} from "node:util"; }
declare module "stream" { export * from "node:stream"; export {default} from "node:stream"; }
declare module "stream/promises" { export * from "node:stream/promises"; export {default} from "node:stream/promises"; }
declare module "stream/consumers" { export * from "node:stream/consumers"; export {default} from "node:stream/consumers"; }

interface WebSocketMessageEvent {
  type: "message";
  data: string | Uint8Array | ArrayBuffer;
}

/** RFC 6455 close handshake result (`CloseEvent`-compatible). */
interface WebSocketCloseEvent {
  type: "close";
  code: number;
  reason: string;
  wasClean: boolean;
}

interface WebSocketErrorEvent {
  type: "error";
  message: string;
  error?: unknown;
}

declare class WebSocket extends EventTarget {
  static readonly CONNECTING: 0;
  static readonly OPEN: 1;
  static readonly CLOSING: 2;
  static readonly CLOSED: 3;
  constructor(url: string | URL, protocols?: string | string[] | { protocols?: string | string[]; tls?: {ca?:string; handshakeTimeout?:number} });
  readonly url: string;
  readonly readyState: 0 | 1 | 2 | 3;
  readonly protocol: string;
  readonly extensions: string;
  /** Inbound binary shape: `"arraybuffer"` (default) or `"uint8array"` (zero-copy native view). */
  binaryType: "arraybuffer" | "uint8array";
  readonly bufferedAmount: number;
  onopen: ((ev: Event) => void) | null;
  onmessage: ((ev: WebSocketMessageEvent) => void) | null;
  onerror: ((ev: WebSocketErrorEvent) => void) | null;
  onclose: ((ev: WebSocketCloseEvent) => void) | null;
  send(data: string | Uint8Array | ArrayBuffer): void;
  close(code?: number, reason?: string): void;
}

declare module "node:ws" {
    export const WebSocket: typeof globalThis.WebSocket;
    export default WebSocket;
}
declare module "ws" { export * from "node:ws"; export {default} from "node:ws"; }

/** What a TinyGL sketch did (docs/modules/tgl.md). Numbers are absent when it never drew. */
interface TglReport {
    ok: boolean;
    error?: {line: number; col: number; message: string};
    renderer?: "v3d" | "wireframe";
    frames?: number; fps?: number; triangles?: number; vertices?: number; draws?: number; dropped?: number;
    script_us?: number; gpu_us?: number; bin_us?: number; render_us?: number;
    v3d_percent?: number; qpu_percent?: number | null; temp_c?: number | null;
    memory?: number; code?: number;
    /** Pixels that differ from the top left one. */
    pixels?: number;
    shot?: string; shot_error?: number;
    /** printf output, up to 2 KiB. */
    output: string; output_cut?: boolean;
}
/** Compile C source and draw frames off screen (0 to 600, default 30). shot: PNG path. */
declare function tglRun(source: string, options?: {frames?: number; shot?: string}): TglReport;
/** Declarations of every function and constant a sketch can use. */
declare function tglApi(): string[];
