// Use the same edited XHono.ts.czc as zcode-server.mjs. Alternate buffer
// writes, method dispatch and field reads, changing the input each round.
let checked = 0;
for (let pass = 0; pass < 2; pass++) {
  toggle("/sd/XHono.ts", 15);
  try {
    for (let i = 0; i < 128; i++) {
      const n = pass * 128 + i + 1;
      const check = (path, expected) => {
        const got = oxideRoute(path, n);
        if (got !== expected) throw Error(path + " input=" + n + " got=" + got);
        checked++;
      };
      check("/ping", n);
      check("/f", 4);
      check("/wrong", -7);
      check("/edit", 67 * n);
      check("/i", -7);
      check("/method", 1664);
      check("/u", 15);
      check("/field", 1664);
      check("/num", 1664);
      if (i % 8 === 0) check("/verify", 1);
    }
  } finally {
    toggle();
  }
}
console.log("epochs-ok", checked);
