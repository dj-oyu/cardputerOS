const keys15=["render","setLayout","getLayout","setRenderer","header","status","set","get","newResponse","body","text","json","html","redirect","notFound"];
let previous:any;
let partial:any;
function blockMiddle(o:any){
  partial=o;
  Object.defineProperty(o,"b",{value:9,configurable:false,writable:false});
  return 1
}
class Blocked {
  before=blockMiddle(this);
  a=()=>this.before;
  b=()=>this.a();
  c=()=>this.b();
}
function makePair(n:number){
  function Box(this:any,v:number){this.v=v+n}
  const plus=(x:number)=>x+n;
  return {Box,plus}
}
class MoreFields {
  base=2;
  a=()=>this.base;
  b=(x:number)=>x+this.base;
  c=()=>this.b(3);
  d=()=>()=>this.a();
  e=()=>this.c();
}
app.get("/shellcheck",(c:any)=>{
  const keys=Object.keys(c);
  let last=-1;
  for(let j=0;j<keys15.length;j++){
    const k=keys15[j], at=keys.indexOf(k);
    const d=Object.getOwnPropertyDescriptor(c,k);
    if(at<=last||!d||!d.writable||!d.enumerable||!d.configurable||d.value!==c[k]||
      typeof c[k]!=="function"||previous&&c[k]===previous[k])throw Error("field "+k);
    last=at
  }
  if(previous&&previous.getLayout()!==37)throw Error("receiver");
  c.setLayout(37);previous=c;
  const a:any=makePair(4),b:any=makePair(5);
  if(a.Box===b.Box||a.Box.prototype===b.Box.prototype||a.Box.prototype.constructor!==a.Box||
    !a.Box.name||a.Box.name!==b.Box.name||a.Box.length!==1||a.plus.length!==1||a.plus(6)!==10||
    Object.prototype.hasOwnProperty.call(a.plus,"prototype")||new a.Box(8).v!==12)throw Error("function");
  const f=new MoreFields(),g=new MoreFields();
  f.base=9;
  if(f.e()!==12||g.e()!==5||f.d()()!==9||f.a===g.a)throw Error("field captures");
  if(!partial){
    let threw=false;
    try{new Blocked()}catch(e){threw=true}
    if(!threw||!partial||partial.a()!==1||partial.b!==9||"c" in partial)throw Error("partial fields")
  }
  return new Reply("1")
});
