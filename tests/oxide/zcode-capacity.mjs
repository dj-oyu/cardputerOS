// Run on the capacity test kernel with the existing, edited XHono.ts.czc.
// Balance position and previous policy across four blocks. No HTTP or console inside timing.
const routes = Object.entries({
  edit:2814, ping:42, field:1664, method:1664, verify:1,
  f:4, i:-7, u:15, wrong:-7, num:1664
});
const sweep = process.argv.includes("--room") || process.argv.includes("--rotate");
// Each condition occupies each position once, with every other predecessor once.
const row = [0, 1, 7, 2, 6, 3, 5, 4];
const order = process.argv.includes("--rotate") ?
  row.flatMap((_, i) => row.map(k => (k+i)%8)) :
  sweep ? row : process.argv.includes("--four") ? "ABCD" :
  process.argv.includes("--matrix") ? "ABDCBCADCDBADACB" :
  process.argv.includes("--pair") ? "AB" :
  process.argv.includes("--reverse") ? "BAABBAABBAAB" : "ABBAABBAABBA";
for (const cycles of (sweep ? [10] : [1,10])) {
  for (const policy of order) {
    if (sweep) toggle("/sd/XHono.ts", 15, true, policy !== 7, policy === 7 ? 0 : policy*8);
    else if (process.argv.includes("--epoch"))
      toggle("/sd/XHono.ts", 15, policy === "B" || policy === "D", false, 0, false, policy === "A" || policy === "B");
    else if (process.argv.includes("--resize"))
      toggle("/sd/XHono.ts", 15, policy === "B" || policy === "D", false, 0, policy === "A" || policy === "B");
    else toggle("/sd/XHono.ts", 15, policy === "B" || policy === "D", policy === "C" || policy === "D");
    try {
      for (let j = 0; j < cycles; j++) {
        for (const [path, expected] of routes) {
          for (let i = 0; i < 6; i++) {
            if (oxideRoute("/"+path, 42) !== expected) throw Error(path);
          }
        }
      }
    } finally {
      toggle();
    }
  }
}
console.log("capacity-ok");
