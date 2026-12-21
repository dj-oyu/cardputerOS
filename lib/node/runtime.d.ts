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
