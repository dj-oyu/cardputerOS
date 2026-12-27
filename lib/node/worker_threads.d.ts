declare namespace NodeJS {
    interface BuiltinModuleMap {
        worker_threads: typeof import("node:worker_threads");
    }
}
declare module "node:worker_threads" {
    export const isMainThread: boolean;
    export const threadId: number;
    export const parentPort: MessagePort | null;
    export const workerData: any;
    /** Monotonic milliseconds shared by the owner and resident VMs. */
    export function now(): number;
    export function copy(source: ArrayBufferLike, at: number, dest: ArrayBufferLike, offset: number, length: number): void;
    export const coreId: number | undefined;
    export const sleepUntil: ((deadline: number) => boolean) | undefined;
    export interface WorkerOptions { eval?: boolean; workerData?: unknown }
    interface Endpoint {
        on(event: "message", listener: (value: any) => void): this;
        on(event: "error", listener: (error: Error) => void): this;
        on(event: "exit", listener: (code: number) => void): this;
        once: Endpoint["on"];
        off: Endpoint["on"];
        removeListener: Endpoint["on"];
        postMessage(value: unknown): void;
    }
    export interface MessagePort extends Endpoint {}
    export class MessagePort {
        private constructor();
        close(): void;
    }
    export interface Worker extends Endpoint {}
    export class Worker {
        constructor(filename: string, options?: WorkerOptions);
        readonly threadId: number;
        terminate(): Promise<number>;
    }
    const workerThreads: {
        Worker: typeof Worker; MessagePort: typeof MessagePort;
        now: typeof now; copy: typeof copy; coreId: typeof coreId; sleepUntil: typeof sleepUntil;
        isMainThread: boolean; threadId: number; parentPort: MessagePort | null; workerData: any;
    };
    export default workerThreads;
}
declare module "worker_threads" {
    export * from "node:worker_threads";
    export {default} from "node:worker_threads";
}
