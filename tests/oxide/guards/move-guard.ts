class MoveBox {
  constructor(public x:number,public y:number){}
  add(n:number){return this.x+this.y+n}
}
function moveArgs(x:number){
  const b=new MoveBox(2,3);
  const n=arguments.length;
  const last=arguments[n-1];
  return b.add.call(b,x)+last+n
}
function moveTail(x:number):number{
  if(x===0)return 7;
  return moveTail(x-1)
}
function moveLoop(b:MoveBox){
  let s=0;
  for(let i=0;i<5003;i++)s+=b.add(i&1);
  return s
}
app.get("/movecheck",()=>{
  const args:[number,number]=[2,3];
  const b=new MoveBox(...args);
  if(b.add.apply(b,[4])!==9 || (moveArgs as any)(1,20,30)!==39)return new Reply("2");
  const f=b.add.bind(b);
  if(f(4)!==9 || f(...[7] as [number])!==12 || moveTail(21)!==7)return new Reply("3");
  try{(null as any).missing()}catch(e){
    if(moveLoop(b)===27516 && b.add(5)===10)return new Reply("1")
  }
  return new Reply("4")
})
