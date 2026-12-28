import { Hono } from "./h/preset/tiny.js";
class Reply {
  body: string;
  constructor(body:string){ this.body=body }
}
(globalThis as any).Response=Reply;
const app:any=new Hono();
app.onError((e:any)=>{throw e});
function plusF(n:number,d:Float64Array,a:Float64Array,b:Float64Array){
  for(let i=0;i<n;i++) d[i]=a[i]+b[i];
  return n
}
function plusI(n:number,d:Int32Array,a:Int32Array,b:Int32Array){
  for(let i=0;i<n;i++) d[i]=a[i]+b[i];
  return n
}
function plusU(n:number,d:Uint32Array,a:Uint32Array,b:Uint32Array){
  for(let i=0;i<n;i++) d[i]=a[i]+b[i];
  return n
}
function control(x:number|string){return String(x)}
const N=8195;
const df=new Float64Array(N),af=new Float64Array(N),bf=new Float64Array(N);
const di=new Int32Array(N),ai=new Int32Array(N),bi=new Int32Array(N);
const du=new Uint32Array(N),au=new Uint32Array(N),bu=new Uint32Array(N);
af.fill(1.5);bf.fill(2.5);ai.fill(-12);bi.fill(5);au.fill(9);bu.fill(6);
app.get("/f",()=>{plusF(N,df,af,bf);return new Reply(String(df[N-1]))});
app.get("/i",()=>{plusI(N,di,ai,bi);return new Reply(String(di[N-1]))});
app.get("/u",()=>{plusU(N,du,au,bu);return new Reply(String(du[N-1]))});
app.get("/wrong",()=>{di[6]=0;(plusF as any)(7,di,ai,bi);return new Reply(String(di[6]))});
app.get("/ping",(c:any)=>new Reply(control(c.env.n)));
app.get("/verify",()=>{
  const x=new Float64Array(260),y=new Float64Array(260),z=new Float64Array(260);
  for(let i=0;i<260;i++){x[i]=i+0.25;y[i]=i*3}
  x[4]=NaN;
  for(const n of [259,259,17,7,1,0,260]){
    z.fill(-1);
    plusF(n,z,x,y);
    for(let i=0;i<260;i++){
      const v=i<n?x[i]+y[i]:-1;
      if(z[i]!==v && !(v!==v && z[i]!==z[i]))throw Error("float "+i);
    }
  }
  const a=new Int32Array(261),b=new Int32Array(261),d=new Int32Array(261);
  const u=new Uint32Array(261),v=new Uint32Array(261),w=new Uint32Array(261);
  for(let i=0;i<261;i++){a[i]=2147483600+i;b[i]=i*37;u[i]=4294967280+i;v[i]=i*11}
  plusI(261,d,a,b);plusU(261,w,u,v);
  for(let i=0;i<261;i++)if(d[i]!==((a[i]+b[i])|0)||w[i]!==((u[i]+v[i])>>>0))throw Error("int "+i);
  plusI(261,a,a,b);
  if(a[31]!==d[31])throw Error("alias");
  const short=new Int32Array(2);
  plusI(2,d,short,b);plusI(3,d,short,b);
  if(d[2]!==0)throw Error("short");
  return new Reply("1");
});
function route(path:string,n:number){
  return Number(app.fetch({url:"http://localhost"+path,method:"GET"},{n}).body)
}
(globalThis as any).route=route;

// These loops share the same arithmetic, with and without object access.
class Mixer {
  bias=17;
  mix(x:number,y:number):number {
    return ((((x+y)^13)+11)^5)|0
  }
}
function numeric(n:number,delta:number):number {
  let x=0;
  for(let i=0;i<n;i++) x=((((x+delta)^13)+11)^5)|0;
  return x
}
function fields(m:Mixer,n:number):number {
  let x=0;
  for(let i=0;i<n;i++) x=((((x+m.bias)^13)+11)^5)|0;
  return x
}
function methods(m:Mixer,n:number):number {
  let x=0;
  for(let i=0;i<n;i++) x=m.mix(x,m.bias);
  return x
}
const mixer=new Mixer();
app.get("/num",()=>new Reply(String(numeric(64,17))));
app.get("/field",()=>new Reply(String(fields(mixer,64))));
app.get("/method",()=>new Reply(String(methods(mixer,64))));
