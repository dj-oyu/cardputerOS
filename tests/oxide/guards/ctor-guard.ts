class CtorSample {
  env:any={};
  x:number;
  ref:any;
  constructor(req:any, opts?:any) {
    this.ref=req;
    if(opts){this.env=opts.env;this.x=opts.x}else this.x=-1
  }
}
class CtorCopy {
  env:any={};
  x:number=0;
  constructor(req:any, opts:any) {
    if(opts){this.env=opts.env;this.x=opts.x}
  }
}
class CtorOther {
  env:any;
  x:number;
  constructor(req:any,opts:any){this.env=opts;this.x=Object.keys(opts).length}
}
function variableCtor(C:any,x:number,env:any){return new C(1,{x,env})}
function capturedClass(n:number){
  return class {
    v=n;
    a=()=>this.v+n;
    b=(d:number)=>this.v+=d;
    c=()=>this.a();
    d=()=>()=>this.v+n;
  }
}
let oldContext:any;
app.get("/ctxcheck",(c:any)=>{
  const names=Object.keys(c);
  const desc=Object.getOwnPropertyDescriptor(c,"setLayout");
  const set=c.setLayout, get=c.getLayout;
  if(!desc||!desc.enumerable||!desc.writable||!desc.configurable||desc.value!==set||
     names.indexOf("setLayout")<0||names.indexOf("setLayout")>names.indexOf("getLayout")||
     typeof set!=="function"||set!==c.setLayout||set.length!==1)throw Error("descriptor");
  set(41);
  if(get()!==41||c.getLayout()!==41||c.env.n!==42)throw Error("lexical this");
  c.set("x",19);
  if(c.get("x")!==19)throw Error("private");
  if(oldContext&&(oldContext.setLayout===set||oldContext.getLayout()!==42))throw Error("shared");
  set(42);oldContext={setLayout:set,getLayout:get};
  c.setLayout=()=>17;
  if(c.setLayout()!==17||!delete c.getLayout||get()!==42)throw Error("replace");
  return new Reply("1")
});
app.get("/ctorcheck",()=>{
  const env={n:10};
  for(let i=0;i<6;i++){
    const a=variableCtor(CtorCopy,i,env);
    if(a.x!==i||a.env!==env)throw Error("copy");
  }
  const alt=variableCtor(CtorOther,3,env);
  if(alt.x!==2||alt.env.env!==env||alt.env.x!==3)throw Error("retained");
  const a=new CtorSample(1),b=new CtorSample(2);
  if(a.env===b.env||a.x!==-1)throw Error("initial");
  const order:number[]=[];
  const t=new CtorCopy(2,{get env(){order.push(1);return env},get x(){order.push(2);return 3}});
  if(t.env!==env||order.join("")!=="12")throw Error("getters");
  const K=capturedClass(2);
  const left=new K(),right=new K(),f=left.a;
  if(f===right.a||f()!==4||left.b(7)!==9||left.c()!==11||right.c()!==4||left.d()()!==11)throw Error("captures");
  return new Reply("1")
});
app.get("/pathcheck",()=>{
  const h:any=new Hono();
  h.get("/probe",(c:any)=>new Reply(String(c.env.n)));
  const standard=h.getPath;
  const req={url:"http://localhost/probe",method:"GET"};
  if(h.fetch(req,{n:8}).body!=="8")throw Error("standard");
  let count=0;
  h.getPath=function(r:any){count+=arguments[1].env.n;return "/probe"};
  h.fetch(req,{n:7});
  h.getPath=(r:any,...extra:any[])=>{count+=extra[0].env.n;return "/probe"};
  h.fetch(req,{n:5});
  h.getPath=(r:any,opts:any)=>{count+=opts.env.n;return "/probe"};
  h.fetch(req,{n:3});
  h.getPath=standard;
  if(count!==15||h.fetch(req,{n:4}).body!=="4")throw Error("args");
  return new Reply("1")
});
