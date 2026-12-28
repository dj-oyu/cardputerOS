function car(x:any,y:any,t:number){
  const p={first:x,last:y};
  if(t)return p.first;
  return p.last
}
function overlap(x:number,y:number,t:number){
  const p={first:x,last:y};
  let q=p;
  if(t)q={first:9,last:11};
  return q.last
}
function aliasWrite(x:number,y:number){
  const p={first:x,last:y};
  const q=p;
  q.first++;
  return p.first+p.last
}
function sourceWrite(x:number,y:number){
  const p={first:x,last:y};
  x++;
  return p.first+x
}
function throwsAndReads(x:number){
  const p={first:x,last:4};
  try {if(x)throw p;return p.last}
  catch(e:any){return e.first}
}
function captured(x:number){
  const p={first:x,last:4};
  return ()=>p.first+p.last
}
function eight(a:number,b:number){
  const p={a,b,c:a,d:b,e:a,f:b,g:a,h:b};
  return p.a+p.h
}
app.get("/objectguard",()=>{
  const value={n:1};
  if(car(value,null,1)!==value||car(5,undefined,0)!==undefined||
     1/car(-0,1,1)!==-Infinity||!isNaN(car(1,NaN,0)))throw Error("value");
  if(overlap(1,2,0)!==2||overlap(1,2,1)!==11||aliasWrite(2,4)!==7||
     sourceWrite(3,4)!==7||throwsAndReads(3)!==3||throwsAndReads(0)!==4||
     captured(7)()!==11||eight(2,7)!==9)throw Error("escape");
  let reads=0;
  const proto={get inherited(){reads++;return 123}};
  for(let round=0;round<24;round++){
    const o:any=Object.create(proto);
    for(let i=0;i<100;i++)o["key"+i]=i+round;
    for(let i=0;i<100;i++)if(o["key"+i]!==i+round)throw Error("collision");
    for(let i=0;i<100;i+=2)delete o["key"+i];
    for(let i=0;i<100;i++)if(o["key"+i]!==((i&1)?i+round:undefined))throw Error("delete");
    if(o.inherited!==123||o.absent!==undefined)throw Error("prototype");
    Object.defineProperty(o,"key3",{get(){return 101}});
    if(o.key3!==101)throw Error("accessor");
  }
  if(reads!==24)throw Error("getter count");
  let saved:any=[];
  for(let i=0;i<12000;i++){
    const x=allocate(i,i+1);
    if((i&255)===0)saved.push(x);
    if(x.first!==i||x.last!==i+1)throw Error("header");
  }
  for(let i=0;i<saved.length;i++)if(saved[i].last!==i*256+1)throw Error("live");
  return new Reply("1")
});
