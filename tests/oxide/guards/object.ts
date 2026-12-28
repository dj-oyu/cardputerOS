function pairRead(x:number,y:number) {
  const p={first:x,last:y};
  return (p.first+p.last)|0
}
function chooseRead(x:number,y:number,t:number) {
  const p={first:x,last:y};
  let r;
  if(t)r=p.first;else r=p.last;
  return (r+1)|0
}
function joinRead(x:number,y:number,t:number) {
  const p={first:x,last:y};
  let r;
  if(t)r=3;else r=7;
  return (r+p.last)|0
}
function escaped(x:number,y:number,t:number) {
  const p={first:x,last:y};
  if(t)p.last=77;
  return p
}
function allocate(x:number,y:number) {return {first:x,last:y}}
app.get("/pair",()=>{let s=0;for(let i=0;i<48;i++)s+=pairRead(i,5);return new Reply(String(s))});
app.get("/branch",()=>{let s=0;for(let i=0;i<48;i++)s+=chooseRead(i,5,i&1);return new Reply(String(s))});
app.get("/join",()=>{let s=0;for(let i=0;i<48;i++)s+=joinRead(i,5,i&1);return new Reply(String(s))});
app.get("/alloc",()=>{const a=[];for(let i=0;i<48;i++)a.push(allocate(i,5));return new Reply(String(a[47].first))});
app.get("/lookup",()=>{const o={a:1,b:2,c:3,d:4};let s=0;for(let i=0;i<48;i++)s+=Object.prototype.hasOwnProperty.call(o,"a")?1:0;return new Reply(String(s))});
app.get("/safe",()=>{
  const a=escaped(1,3,1),b=escaped(1,3,0);
  if(a===b||a.last!==77||b.last!==3)throw Error("identity");
  if(pairRead(3,4)!==7||chooseRead(11,9,0)!==10||chooseRead(11,9,1)!==12||joinRead(11,9,0)!==16||joinRead(11,9,1)!==12)throw Error("flow");
  return new Reply("1")
});
