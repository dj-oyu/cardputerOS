function unpack(x:number) {
  return {v:x}.v;
}
function polymorphic(o:{v:number}) { return o.v }
function buildReader(n:number) { return ()=>n }
app.get("/scalar",()=>{
  let total=0;
  for(let i=0;i<48;i++)total+=unpack(i);
  return new Reply(String(total))
});
app.get("/multi",()=>{
  let total=0;
  const a={v:1},b={tag:1,v:2},d={tag:1,n:3,v:3};
  for(let i=0;i<48;i++)total+=polymorphic(i%3===0?a:i%3===1?b:d);
  return new Reply(String(total))
});
app.get("/capture",()=>{
  let total=0;
  for(let i=0;i<48;i++)total+=buildReader(i)();
  return new Reply(String(total))
});
app.get("/checks",()=>{
  const a=buildReader(7),b=buildReader(9);
  if(a===b||a()!==7||b()!==9)throw Error("capture");
  let hits=0;
  const o={get v(){hits++;return 4}};
  const f={v:5};
  if(polymorphic(o)+polymorphic(f)+polymorphic(o)!==13||hits!==2)throw Error("getter");
  Object.defineProperty(f,"v",{get(){return 10}});
  if(polymorphic(f)!==10)throw Error("mutation");
  const obj={v:7}; const wrap={v:obj}; if(wrap.v!==obj)throw Error("escape");
  return new Reply("1")
});
