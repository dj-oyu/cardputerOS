// Four arguments keep the native call-link path eligible. Addition after
// the recursive call prevents tail-call elimination.
function linkDepth(n:number,x:number,y:number,fail:boolean):number {
  if(n===0){
    if(fail)throw new Error("depth")
    return x+y
  }
  return 1+linkDepth(n-1,x+1,y,fail)
}
app.get("/linkcheck",()=>{
  for(const n of [0,1,7,8,9,17,32]){
    if(linkDepth(n,2,3,false)!==5+2*n)return new Reply("2");
    try{
      linkDepth(n,2,3,true);
      return new Reply("3")
    }catch(e:any){
      if(e.message!=="depth")return new Reply("4")
    }
    if(linkDepth(n,3,4,false)!==7+2*n)return new Reply("5")
  }
  return new Reply("1")
})
