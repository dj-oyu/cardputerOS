const routes = Object.entries({
  ping:42, edit:2814, num:1664, field:1664, method:1664,
  f:4, i:-7, u:15, wrong:-7, verify:1
});
toggle("F", 15);
try {
  for (let round = 0; round < 60; round++) {
    for (const [path, expected] of routes) {
      if (oxideRoute("/"+path, 42) !== expected) throw Error(path);
    }
  }
} finally { toggle(); }
console.log("calls-ok");
