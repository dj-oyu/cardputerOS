function triple(a:any){
  const [x,y,z]=a;
  return [x,y,z]
}
class BaseArgs {
  values:any[];
  constructor(...args:any[]){this.values=args}
}
class ForwardArgs extends BaseArgs {}
app.get("/guard",()=>{
  const dense=triple([11,22,33]);
  if(dense.join(",")!=="11,22,33")throw Error("dense");
  const hole=triple([11,,33]),short=triple([44]);
  if(hole[1]!==undefined||hole[2]!==33||short[0]!==44||short[2]!==undefined)throw Error("holes");
  let reads=0;
  const a=[1,2,3];
  Object.defineProperty(a,"1",{get(){reads++;return 99}});
  if(triple(a)[1]!==99||reads!==1)throw Error("getter");
  let closed=0;
  const iter={[(globalThis as any).Symbol.iterator](){
    let n=0;
    return {next(){return {value:1<<n++,done:false}},return(){closed++;return {done:true}}}
  }};
  if(triple(iter)[2]!==4||closed!==1)throw Error("iterator close");
  const args=new ForwardArgs(1,2,3,4,5);
  if(args.values.join(",")!=="1,2,3,4,5")throw Error("derived");
  const readers=[];
  for(let i=0;i<64;i++)readers.push(buildReader(i));
  for(let i=0;i<64;i++)if(readers[i]()!==i)throw Error("scope");
  const other={v:42};
  if(unpack(other as any)!==(other as any))throw Error("identity");
  const protos=[];
  for(let j=0;j<32;j++)protos.push({tag:j});
  for(let i=0;i<1024;i++){
    const p=protos[i%32],v=Object.create(p);
    if(Object.getPrototypeOf(v)!==p||v.tag!==i%32)throw Error("prototype");
  }
  return new Reply("1")
});
