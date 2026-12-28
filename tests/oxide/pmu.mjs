// Rotate which code variant receives each logical request position.
const rotation=0
const routes=["ping","method","field"]
const order=[0,1,3,2]
const rows=[]
toggle(0)
try{
  if(oxideRoute("/verify",0)!==1||oxideRoute("/wrong",0)!==-7)throw Error("verify")
  for(let i=0;i<5;i++)console.log("cal",measure(3))
  for(let j=0;j<36;j++){
    for(let i=0;i<3;i++){
      const k=(i+j)%3
      const values=[]
      for(const index of order){
        const label=(index+j+rotation)%4
        toggle(label%3)
        values[label]=measure(k)
      }
      if(j>=4)rows.push("pmu "+rotation+" "+j+" "+routes[k]+" "+values.join(" "))
    }
  }
}finally{toggle()}
for(const row of rows)console.log(row)
console.log("pmu-ok")
