function readLoop(x:number,y:number,n:number){
  const p={x,y};
  let s=0;
  for(let i=0;i<n;i++)s=(s+p.x+p.y)|0;
  return s
}
function makeLoop(x:number,y:number,n:number){
  let s=0;
  for(let i=0;i<n;i++){const p={x,y};s=(s+p.x+p.y)|0}
  return s
}
function writeLoop(x:number,y:number,n:number){
  const p={x,y};
  for(let i=0;i<n;i++){p.x=(p.x+p.y)|0}
  return p.x
}
function update(x:number,y:number,t:number){
  const p={x,y};
  if(t)p.x=y;else p.y=x;
  return (p.x+p.y)|0
}
function plusOne(x:number){return (x+1)|0}
function across(x:number,y:number,f:(x:number)=>number){
  const p={x,y};
  const z=f(p.x);
  return (z+p.y)|0
}
function callLoop(x:number,y:number,n:number,f:(x:number)=>number){
  const p={x,y};
  for(let i=0;i<n;i++){p.x=f(p.x)}
  return (p.x+p.y)|0
}
app.get("/read",()=>new Reply(String(readLoop(2,3,48))));
app.get("/make",()=>new Reply(String(makeLoop(2,3,48))));
app.get("/write",()=>new Reply(String(writeLoop(2,3,48))));
app.get("/update",()=>{let s=0;for(let i=0;i<48;i++)s+=update(2,3,i&1);return new Reply(String(s))});
app.get("/across",()=>{let s=0;for(let i=0;i<48;i++)s+=across(i,3,plusOne);return new Reply(String(s))});
app.get("/callloop",()=>new Reply(String(callLoop(2,3,48,plusOne))));
app.get("/flowcheck",()=>{
  if(readLoop(2,3,0)!==0||makeLoop(2,3,1)!==5||writeLoop(7,3,0)!==7||
     update(2,3,0)!==4||update(2,3,1)!==6||across(6,7,x=>x*2)!==19||
     callLoop(1,3,2,x=>x*2)!==7)throw Error("flow");
  return new Reply("1")
});
