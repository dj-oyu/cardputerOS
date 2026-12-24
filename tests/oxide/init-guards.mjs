toggle("F",15);
for(let i=0;i<100;i++) {
  if(oxideRoute("/init",42)!==34 || oxideRoute("/ping",42)!==42) throw Error("initializer");
}
if(!toggle().endsWith(" 0")) throw Error("leak");
console.log("init-guards-ok");
