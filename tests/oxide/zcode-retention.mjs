const routes = Object.entries({
  edit:2814, ping:42, field:1664, method:1664, verify:1,
  f:4, i:-7, u:15, wrong:-7, num:1664
});
function check(path, n, expected) {
  if (oxideRoute(path, n) !== expected) throw Error(path);
}
function normal(rounds) {
  for (let j=0; j<rounds; j++)
    for (const [path, expected] of routes)
      for (let i=0; i<6; i++) check("/"+path, 42, expected);
}
function snap(stage) { check("/!snap", stage, stage); }
for (const [path, size] of [["/!dense",262144], ["/!objects",32768]]) {
  for (const mode of (process.argv.includes("--resize") ? [4,5,0,1] : [0,1])) {
    console.log("BURST",path,size,mode);
    toggle("/sd/XHono.ts",15,!!(mode&1),false,0,!!(mode&4));
    try {
      normal(2);
      snap(-1);
      for (let pass=0; pass<2; pass++) {
        const base=10*(pass+1);
        check(path,size,2*size-(path==="/!dense"?1:0));
        snap(base);
        normal(1);
        snap(base+1);
        normal(9);
        snap(base+2);
        snap(-base);
      }
    } finally { toggle(); }
  }
}
console.log("retention-ok");
