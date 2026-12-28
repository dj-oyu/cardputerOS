import http from "node:http";
const url = "http://127.0.0.1:8123";
const now = () => performance.now();
const t = now();
toggle("/sd/XHono.ts", 15);
console.log("oxide-open-ms", now()-t);
let served = 0;
const server = http.createServer((req, res) => {
  const result = oxideRoute(req.url, 42);
  served++;
  res.end(String(result));
});
try {
  await new Promise((resolve,reject) => {
    server.once("error", reject);
    server.listen(8123, "127.0.0.1", resolve);
  });
  console.log("hono-listening", url);
  for (const [path, expected] of Object.entries({
    edit: 2814, ping: 42, field: 1664, method: 1664, verify: 1,
    f: 4, i: -7, u: 15, wrong: -7, num: 1664
  })) {
    const times = [];
    for (let i=0; i<6; ++i) {
      const start = now();
      const r = await fetch(url + "/" + path);
      const body = await r.text();
      if (r.status !== 200 || body !== String(expected)) throw Error(path+" "+body);
      const us = Math.round((now()-start)*1000);
      if (i) times.push(us);
      else console.log("GET", path, r.status, body, "first-us", us);
    }
    console.log("median-us", path, times.sort((a,b)=>a-b)[2]);
  }
  if (served !== 60) throw Error("count");
} finally {
  await new Promise(resolve => server.close(resolve));
  toggle();
}
console.log("hono-oxide-ok", served);
