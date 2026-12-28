((host,data,file)=>{
    const id=host(0),shared=[];
    class Port {
        constructor(target){ this.target=target; this.listeners=new Map(); }
        on(name,fn){
            if(typeof fn!=="function")throw TypeError("Expected listener");
            let list=this.listeners.get(name);
            if(!list)this.listeners.set(name,list=[]);
            list.push(fn); return this;
        }
        once(name,fn){
            const wrapper=(...args)=>{ this.off(name,wrapper);fn(...args); };
            return this.on(name,wrapper);
        }
        off(name,fn){
            const list=this.listeners.get(name),i=list?.indexOf(fn);
            if(i>=0)list.splice(i,1);
            return this;
        }
        removeListener(name,fn){return this.off(name,fn)}
        emit(name,...args){
            const list=this.listeners.get(name);
            if(!list?.length)return false;
            for(const f of list.slice())f.apply(this,args);
            return true;
        }
        postMessage(value,transfer){
            if(transfer!==undefined)throw TypeError("Worker transfer lists are unsupported");
            const s=JSON.stringify(value,(_,item)=>{
                if(item instanceof SharedArrayBuffer || item instanceof ArrayBuffer || ArrayBuffer.isView(item))
                    throw TypeError("Pass shared buffers at startup in workerData");
                return item;
            });
            if(s===undefined||host(4,this.target,s)<0)throw Error("Worker message queue full or invalid");
        }
        poll(){
            for(let i=0;i<8;i++){
                const msg=host(5,this.target);
                if(msg===undefined)return;
                this.emit("message",JSON.parse(msg));
            }
        }
        close(){ this.listeners.clear(); }
    }
    class Worker extends Port {
        constructor(source,options={}){
            if(id||typeof source!=="string")throw TypeError("Expected a worker filename or eval source");
            if(options.eval!==undefined && typeof options.eval!=="boolean")throw TypeError("Expected boolean eval");
            if(options.transferList!==undefined)throw TypeError("Worker transfer lists are unsupported");
            const stores=[];
            const wire=JSON.stringify(options.workerData??null,(key,value)=>{
                if(value instanceof SharedArrayBuffer){
                    let index=stores.indexOf(value);
                    if(index<0){index=stores.length;stores.push(value)}
                    return {__cz_shared:index};
                }
                if(value && typeof value==="object" && Object.hasOwn(value,"__cz_shared"))throw TypeError("Reserved workerData key");
                if(value instanceof ArrayBuffer || ArrayBuffer.isView(value))
                    throw TypeError("Pass SharedArrayBuffer in workerData");
                return value;
            });
            const target=host(options.eval===true?10:17,source,wire,...stores);
            if(typeof target==="string")throw Error(source+": "+target);
            if(target<=0)throw Error("No available worker or capacity exceeded");
            super(target);
            this.threadId=target;
            this.exited=new Promise(resolve=>{this.resolve=resolve});
            this.timer=setInterval(()=>{
                this.poll();
                const done=host(8,target);
                if(!done)return;
                const err=host(7,target);
                host(9,target);
                clearInterval(this.timer);
                this.threadId=-1;
                const code=done===1?0:1;
                this.resolve(code);
                if(err&&!this.stopping&&!this.emit("error",Error(err)))throw Error(err);
                this.emit("exit",code);
            },10);
        }
        terminate(){
            if(this.threadId!==-1){this.stopping=true;host(6,this.target)}
            return this.exited;
        }
    }
    const parentPort=id?new Port(0):null;
    const api={isMainThread:!id,threadId:id,workerData:null,parentPort,Worker,MessagePort:Port,
        now:()=>host(11),copy:(src,at,dst,off,n)=>host(16,src,at,dst,off,n)};
    globalThis.__czWorkers=api;
    if(!id)return ()=>{};
    const now=()=>host(11);
    if(!file)globalThis.performance={now};
    let canvas;
    globalThis.OffscreenCanvas=class {
        constructor(w,h){
            if(canvas)throw Error("One worker canvas");
            host(13,w,h);
            this.width=w;this.height=h;canvas=this;
        }
        getContext(kind){return kind==="2d"?this:null}
        clear(){host(13,this.width,this.height)}
        poseRig(rows,phase){host(12,rows,phase)}
        drawSpriteMesh(tex,xy,cols,rows,mirror=false){host(14,tex,xy,cols,rows,mirror)}
        commit(buffer,offset=0){host(15,buffer,offset)}
    };
    if(file){
        function lazy(op,names){
            let loaded=false,failure;
            for(const name of names.split(" ")){
                Object.defineProperty(globalThis,name,{configurable:true,enumerable:true,
                    get(){
                        if(!loaded){
                            loaded=true;
                            try{
                                if(op===19)globalThis.performance={now};
                                if(op===20)void globalThis.UI;
                                host(op);
                            }catch(e){failure=e;throw e}
                        }
                        if(failure)throw failure;
                        return Object.getOwnPropertyDescriptor(globalThis,name).value;
                    },
                    set(value){
                        Object.defineProperty(globalThis,name,{configurable:true,enumerable:true,writable:true,value});
                    }
                });
            }
        }
        lazy(18,"UI Column Row Text Button Canvas Stack EditField Adjust");
        lazy(20,"redraw G Rect Circle Line Polygon Path SvgText Svg Grid ScrollView List Input Toggle Slider Tabs Modal Progress Chart Image Icon Box requestAnimationFrame cancelAnimationFrame");
        lazy(19,"performance Event CustomEvent EventTarget AbortController AbortSignal structuredClone");
    }
    globalThis.require=name=>{
        if(name==="worker_threads"||name==="node:worker_threads")return api;
        throw Error("Unsupported worker module "+name);
    };
    const timers=new Map();
    let next=0;
    globalThis.setTimeout=(fn,ms=0,...args)=>{
        timers.set(++next,{fn,at:now()+Math.max(0,ms),args});
        return next;
    };
    globalThis.clearTimeout=k=>timers.delete(k);
    api.coreId=host(1);
    api.sleepUntil=deadline=>host(2,deadline);
    return (arg,index)=>{
        if(arg===-1){
            api.workerData=JSON.parse(data,(k,v)=>v&&typeof v==="object"&&Object.hasOwn(v,"__cz_shared")?shared[v.__cz_shared]:v);
            return;
        }
        if(arg!==-2){shared[index]=arg;return}
        parentPort.poll();
        const listening=parentPort.listeners.get("message")?.length;
        let deadline=listening?now()+2:Infinity;
        for(const [k,t] of timers){
            if(t.at<=now()){timers.delete(k);t.fn(...t.args);return true}
            deadline=Math.min(deadline,t.at);
        }
        return deadline!==Infinity && host(2,deadline);
    };
})
