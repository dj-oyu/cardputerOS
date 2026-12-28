let currentTarget:(p:PairArg)=>number=total;
function relayArg(p:PairArg){return currentTarget(p)}
function dynamicArg(x:number,y:number){return relayArg({x,y})}
function dynamicTop(x:number,y:number){return currentTarget({x,y})}
function backwardsArg(x:number,y:number){return pick({y,x})}
function absentArg(a:number,b:number){return pick({a,b} as any)}
function identityArg(p:PairArg){return p}
function realArg(x:number,y:number){return identityArg({x,y})}
function changeArg(p:PairArg){p.x=99;return p.x}
function throwArg(p:PairArg):number{throw Error("expected")}
function pass5(p:PairArg){return deep(p)}
function pass6(p:PairArg){return pass5(p)}
function pass7(p:PairArg){return pass6(p)}
function pass8(p:PairArg){return pass7(p)}
function pass9(p:PairArg){return pass8(p)}
function pass10(p:PairArg){return pass9(p)}
function pass11(p:PairArg){return pass10(p)}
function pass12(p:PairArg){return pass11(p)}
function atLimit(x:number,y:number){return pass12({x,y})}
function overLimit(x:number,y:number){return pass13({x,y})}
function pass13(p:PairArg){return pass12(p)}
function chooseArg(x:number,y:number,f:(p:PairArg)=>number){return f({x,y})}
app.get("/ipaguard",()=>{
  for(let i=0;i<8;i++)if(dynamicArg(i,3)!==i+3||dynamicTop(i,3)!==i+3)throw Error("warm");
  currentTarget=pick;
  if(dynamicArg(7,4)!==7||dynamicTop(7,4)!==7)throw Error("rebind");
  let saved:PairArg[]=[];
  currentTarget=p=>{saved.push(p);return p.y};
  if(dynamicArg(3,8)!==8||dynamicArg(3,8)!==8||saved.length!==2||saved[0]===saved[1])throw Error("retained");
  currentTarget=throwArg;
  let caught=false;try{dynamicArg(1,2)}catch(e){caught=true}
  currentTarget=total;
  if(!caught||dynamicArg(3,4)!==7||dynamicTop(1,5)!==6)throw Error("restore");
  for(let i=0;i<4;i++)if(atLimit(i,2)!==i+2||overLimit(i,3)!==i+3)throw Error("depth");
  if(absentArg(2,3)!==undefined||backwardsArg(2,3)!==2||realArg(1,2)===realArg(1,2))throw Error("object");
  if(chooseArg(3,7,pick)!==3||chooseArg(3,7,changeArg)!==99||chooseArg(3,7,total)!==10)throw Error("variable");
  if(fourthArg(2147483647,1)!==-2147483648||fourthArg(1.25,2.5)!==3||secondArg("2" as any,3)!==23)throw Error("type");
  let effects=0;
  if(sumArg({valueOf(){effects++;return 3}} as any,5)!==8||effects!==1)throw Error("coercion");
  return new Reply("1")
});
