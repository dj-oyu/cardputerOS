// F baseline, G inline field initializers, H also inline primitive charCodeAt.
const routes = [["/ping",42],["/edit",2814],["/num",1664],["/field",1664],["/method",1664],
  ["/f",4],["/i",-7],["/u",15],["/wrong",-7],["/verify",1]];
function check(index) {
  const [path, expected] = routes[index];
  if (oxideRoute(path,42) !== expected) throw Error(path);
}
const order = process.argv[2] === "--score" ? "FFF" : "FHGGHFGFHHFGHGFFGH";
for (const variant of order) {
  toggle(variant,15);
  for(let i=0;i<40;i++)check(i%10);
  toggle(1);
  const times=[];
  for(const index of [0,1,4,-1]) {
    for(let i=0;i<400;i++)check(index<0 ? i%10 : index);
    times.push(Number(toggle(1).split(" ")[0])/400);
  }
  const [_,resident,peak,left]=toggle().split(" ");
  if(Number(left))throw Error("leak");
  console.log("INITBENCH", variant, times.join(" "),resident,peak);
}
console.log("init-ok");
