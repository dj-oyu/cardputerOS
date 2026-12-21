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
