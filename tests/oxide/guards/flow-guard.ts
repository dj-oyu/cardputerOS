function oldInput(x:number,y:number){
 const p={x,y};for(let i=0;i<3;i++)p.x+=x;return p.x+x
}
function sharedInput(x:number){
 const p={x,y:x};p.x=5;return p.x+p.y
}
function aliasChoice(x:number,y:number,t:number){
 const p={x,y};const q=t?p:{x:y,y:x};q.x=9;return p.x
}
function passObject(x:number,y:number,f:(p:{x:number,y:number})=>void){
 const p={x,y};f(p);return p.x
}
app.get("/flowguard",()=>{
 const saved:{x:number,y:number}[]=[];
 for(let i=0;i<3;i++){const p={x:i,y:2};saved.push(p)}
 saved[1].x=7;
 if(saved[0].x!==0||saved[2].x!==2||oldInput(2,3)!==10||sharedInput(3)!==8||
 aliasChoice(1,2,0)!==1||aliasChoice(1,2,1)!==9||passObject(2,3,p=>{p.x=8})!==8)throw Error("escape");
 if(readLoop(1,2,-1)!==0||makeLoop(1,2,0)!==0||writeLoop(2147483647,1,2)!==-2147483647||
 writeLoop(1.5,2.25,2)!==5||writeLoop("2" as any,3,2)!==26||callLoop(1,2,0,plusOne)!==3)throw Error("numbers");
 let caught=false;
 try{across(1,2,()=>{throw Error("expected")})}catch(e){caught=true}
 if(!caught||callLoop(2,3,4,x=>across(x,1,plusOne))!==13)throw Error("reentry");
 return new Reply("1")
});
