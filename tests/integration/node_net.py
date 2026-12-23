"""Exercise the guest TCP stack without external servers or real devices."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--typescript", action="store_true")
parser.add_argument("--trace", action="store_true")
parser.add_argument("--pv", action="store_true", help="Check multicast on the emulated Ethernet interface")
args = parser.parse_args()
build = args.B
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "net.img"
    files = Path(tmp) / "scripts"
    files.mkdir()
    (files / "ready.mjs").write_bytes(Path("tests/integration/node_tcp_ready.mjs").read_bytes())
    (files / "udp.js").write_bytes(Path("tests/integration/node_udp.js").read_bytes())
    (files / "timeouts.js").write_bytes(Path("tests/integration/node_timeouts.js").read_bytes())
    (files / "refs.js").write_bytes(Path("tests/integration/node_refs.js").read_bytes())
    (files / "addresses.js").write_bytes(Path("tests/integration/node_addresses.js").read_bytes())
    if args.pv:
        (files / "dns.mjs").write_bytes(Path("tests/integration/node_dns.mjs").read_bytes())
        (files / "pv.mjs").write_text("""
import {createSocket} from "node:dgram";
import {once} from "node:events";
const socket = createSocket("udp4"), group = "239.255.42.3";
socket.bind(0);
await once(socket,"listening");
socket.addMembership(group);
const received = once(socket,"message");
socket.send("pv",socket.address().port,group);
const [data,peer] = await received;
if (data.toString()!=="pv" || !peer.address.startsWith("10.0.2.")) throw Error("multicast route");
socket.setMulticastInterface(peer.address);
socket.dropMembership(group,peer.address);
socket.close();
console.log("multicast-pv-ok",peer.address);
""")
    (files / "context-http.mjs").write_bytes(Path("tests/integration/node_context_http.mjs").read_bytes())
    (files / "pool.js").write_bytes(Path("tests/integration/node_pool.js").read_bytes())
    (files / "diagnostics.mjs").write_bytes(Path("tests/integration/node_diagnostics.mjs").read_bytes())
    (files / "http-server.js").write_bytes(Path("tests/integration/node_http_server.js").read_bytes())
    (files / "headers.js").write_bytes(Path("tests/integration/node_headers.js").read_bytes())
    (files / "echo.js").write_text("""
import net from "node:net";
const server = net.createServer(s => {
    s.pause();
    setTimeout(() => s.resume(), 25);
    s.on("data", data => s.write(data));
});
server.listen(0, "127.0.0.1", () => {
    const port = server.address().port;
    console.log("listening", port);
    let done = 0;
    for (let i = 1; i <= 3; i++) {
        let total = 0, drained = false, micro = false;
        const c = net.connect({host:"localhost",port}, () => {
            let tick = false;
            Promise.resolve().then(() => { micro = tick; });
            process.nextTick(() => { tick = true; });
            if (c.write(new Uint8Array(131072).fill(i))) throw Error("missing backpressure");
            c.end();
        });
        c.on("drain", () => drained = true);
        c.on("data", data => {
            if (!micro || data.some(byte => byte !== i)) throw Error("payload corrupted");
            total += data.length;
        });
        c.on("end", () => {
            if (!drained || total !== 131072 || c.bytesRead!==total || c.bytesWritten!==total)
                throw Error("incomplete " + total);
            if (++done === 3) {
                server.close();
                console.log("echo-ok", done);
            }
        });
    }
});
""")
    (files / "text.js").write_text("""
import {createServer, connect} from 'node:net';
const s = createServer(peer => {
    peer.write(new Uint8Array([0xe6]));
    setTimeout(() => peer.end(new Uint8Array([0x97,0xa5,0xe2])), 10);
});
s.listen(0, () => {
    let received = "";
    const c = connect(s.address().port).setEncoding("utf8");
    c.on("data", text => received += text);
    c.on("end", () => {
        if (received !== "日�") throw Error("bad UTF-8");
        s.close();
        console.log("utf8-ok");
    });
});
""", encoding="utf-8")
    (files / "idle.js").write_text("""
import {existsSync,writeFileSync,openSync,writeSync,readFileSync} from "node:fs";
const path="/sd/idle-stage.txt";
if (existsSync(path) && readFileSync(path,"utf8")!=="original") throw Error("published on kill");
writeFileSync(path,"original");
writeSync(openSync(path,"w"),"incomplete");
import net from "node:net";
import {createSocket} from "node:dgram";
createSocket("udp4").bind(0,"127.0.0.1");
net.createServer().listen(0, () => console.log("idle-ready"));
""")
    (files / "duplex.js").write_text("""
import net from "node:net";
import {setTimeout as sleep} from "node:timers/promises";
let ends = 0;
async function exchange(peer) {
    peer.pause();
    let total = 0;
    peer.on("data", chunk => total += chunk.length);
    peer.on("end", () => {
        if (total !== 65536) throw Error("short duplex transfer");
        if (++ends === 2) { server.close(); console.log("duplex-ok"); }
    });
    peer.end(new Uint8Array(65536));
    // The live TCP handles must keep the loop running until this deadline.
    await sleep(50, undefined, {ref:false});
    peer.resume();
}
const server = net.createServer(exchange);
server.listen(0, () => {
    const client = net.connect(server.address().port, () => exchange(client));
});
""")
    (files / "refused.js").write_text("""
import {connect} from "node:net";
connect(7779, "127.0.0.1").on("error", e => console.log("refused", e.code));
""")
    demo = """
import {lookup} from "node:dns/promises";
import dns from "dns";
import {isIP,isIPv4,isIPv6} from "node:net";
const addresses = await dns.promises.lookup("localhost",{all:true,family:"IPv4"});
if (!isIPv4(addresses[0].address) || !isIPv6("::1") || isIP("01.2.3.4")!==0)
    throw Error("typed isIP");
await new Promise((resolve,reject)=>dns.lookup("localhost",{all:true},(err,values)=>{
    if (err) reject(err);
    else if (values[0].family!==4) reject(Error("typed callback"));
    else resolve(values);
}));
import dc,{tracingChannel} from "node:diagnostics_channel";
import {channel} from "diagnostics_channel";
const job=tracingChannel("typed");
let phases="";
const observer={start:()=>{phases+="start";},asyncEnd:()=>{phases+="end";}};
job.subscribe(observer);
const result=await job.tracePromise(async()=>42);
if (result!==42 || phases!=="startend" || !job.unsubscribe(observer)) throw Error("typed trace");
let messages=0;
const listener=()=>{messages++;};
dc.subscribe("http.server.request.start",listener);
if (!channel("http.server.request.start").hasSubscribers) throw Error("typed diagnostics");
import http, {Agent} from "node:http";
http.validateHeaderName("X-Typed");
http.validateHeaderValue("X-Typed","value");
const typedHeaders = new Headers([["Set-Cookie","id=1"],["Set-Cookie","lang=ja"]]);
if (typedHeaders.getSetCookie().length!==2) throw Error("typed cookies");
const typedHttp = http.createServer((req,res)=>{
    const names = req.rawHeaders;
    if (!names.includes("X-Typed") || req.headersDistinct["x-typed"].length!==2)
        throw Error("typed distinct");
    res.setHeaders(typedHeaders).writeHead(200,"OK",{"Trailer":"X-End"});
    res.addTrailers({"X-End":"done"});
    res.end();
});
await new Promise((resolve,reject)=>typedHttp.listen(0,"127.0.0.1",()=>{
    const req=http.request({host:"127.0.0.1",port:typedHttp.address()!.port,agent:false},res=>{
        res.on("end",()=>{
            if (res.headers["set-cookie"]?.length!==2 || res.trailers["x-end"]!=="done")
                reject(Error("typed headers"));
            else resolve(true);
        });
        res.resume();
    });
    req.on("error",reject);
    req.setHeader("X-Typed","first").appendHeader("x-typed","second");
    if (!req.hasHeader("x-typed") || !req.getRawHeaderNames().includes("X-Typed"))
        throw Error("typed name");
    req.end();
}));
typedHttp.close();
if (!dc.unsubscribe("http.server.request.start",listener) || !messages) throw Error("typed server events");
const cancelled=http.get("http://localhost/",{signal:AbortSignal.abort("typed stop")});
await new Promise((resolve,reject)=>{
    let failed=false;
    cancelled.on("error",error=>{
        failed=error.code==="ABORT_ERR" && error.cause==="typed stop";
    });
    cancelled.once("close",()=>{
        if (failed && cancelled.destroyed && !cancelled.aborted) resolve(true);
        else reject(Error("typed request abort"));
    });
});
const pool = new Agent({keepAlive:true,maxFreeSockets:2,scheduling:"fifo",timeout:500});
if (pool.getName({host:"localhost",port:80}) !== "localhost:80:" || !http.globalAgent.keepAlive)
    throw Error("typed agent");
pool.destroy();
const host = http.createServer({keepAliveTimeout:2500,keepAliveTimeoutBuffer:300});
host.maxRequestsPerSocket = 5;
host.setTimeout(250, socket=>socket.setTimeout(0));
if (host.timeout!==250) throw Error("typed timeout");
host.closeIdleConnections();
host.closeAllConnections();
if (host.keepAliveTimeout !== 2500) throw Error("typed server");
import {Socket, createServer} from "node:net";
import {isReadable,isWritable,isDisturbed,isErrored} from "node:stream";
import {createSocket} from "node:dgram";
import {once} from "events";
const udp = createSocket({type:"udp4",reuseAddr:true});
udp.unref().ref().bind({address:"0.0.0.0",port:0});
await once(udp,"listening");
udp.addMembership("239.42.3.2","127.0.0.1");
udp.setMulticastInterface("127.0.0.1");
udp.setMulticastLoopback(true);
udp.setMulticastTTL(1);
const received = once(udp,"message");
udp.send(["type", "d"],udp.address().port,"239.42.3.2");
const [payload,info] = await received;
if (payload.toString()!=="typed" || info.size!==5) throw Error("udp loopback");
udp.dropMembership("239.42.3.2","127.0.0.1");
udp.close();
const {address, family} = await lookup("localhost");
const server = createServer(socket => {
    const here = socket.address();
    if (!("port" in here) || here.port!==server.address()!.port ||
        socket.remoteFamily!=="IPv4" || socket.remoteAddress!==address) throw Error("peer");
    server.getConnections((err,count)=>{
        if (err || count!==1 || !server.listening) throw Error("count");
        socket.end("hello");
    });
});
server.maxConnections=2;
const stop = new AbortController();
server.unref().ref().listen({port:0,host:address,signal:stop.signal}, () => {
    const client = new Socket({signal:new AbortController().signal}).unref().ref()
        .connect({port:server.address()!.port,host:address,signal:new AbortController().signal});
    client.setTimeout(1000,()=>client.destroy());
    client.on("data", data => {
        if (!isReadable(client) || !isWritable(client) || !isDisturbed(client) || isErrored(client))
            throw Error("socket state");
        if (client.bytesRead!==5 || client.readyState!=="open" || !client.localPort ||
            client.remotePort!==server.address()!.port) throw Error("typed socket");
        console.log("lookup-ok", family, address, data.toString());
    });
    client.on("end", () => stop.abort());
});
"""
    (files / "demo.ts").write_text(demo.replace("lookup-ok", "compiled-ok"))
    (files / "demo.js").write_text(demo.replace("!.port", ".port"))
    extra = ["--extra", f"{build / 'tools/typescript'}=tools/typescript"] if args.typescript else []
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    *(["--set","ssh.enabled=0","--set","net.ntp_auto=0",
                       "--set","net.ip=10.0.2.15","--set","net.dns=127.0.0.1"] if args.pv else []),
                    "-B", build, "-o", card, "--extra", "lib/node/sd=tools/node",
                    "--extra", f"{files}=scripts", *extra], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial node /sd/scripts/echo.js\n; wait echo-ok 3",
        r"sleep 0.2; serial node /sd/scripts/ready.mjs\n; wait tcp-ready-ok",
        r"sleep 0.2; serial node /sd/scripts/duplex.js\n; wait duplex-ok",
        r"sleep 0.2; serial node /sd/scripts/context-http.mjs\n; wait context-http-ok",
        r"sleep 0.2; serial node /sd/scripts/pool.js\n; wait pool-ok",
        r"sleep 0.2; serial node /sd/scripts/diagnostics.mjs\n; wait diagnostics-ok",
        r"sleep 0.2; serial node /sd/scripts/http-server.js\n; wait server-keepalive-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/headers.js\n; wait headers-ok",
        r"sleep 0.2; serial node /sd/scripts/text.js\n; wait utf8-ok",
        r"sleep 0.2; serial node /sd/scripts/refused.js\n; wait refused ECONNREFUSED",
        r"sleep 0.2; serial node /sd/scripts/demo.js\n; wait lookup-ok 4 127.0.0.1 hello",
        r"sleep 0.2; serial node /sd/scripts/udp.js\n; wait multicast-ok; wait udp-ok",
        r"sleep 0.2; serial node /sd/scripts/timeouts.js\n; wait timeouts-ok",
        r"sleep 0.2; serial node /sd/scripts/refs.js\n; wait refs-ok",
        r"sleep 0.2; serial node /sd/scripts/addresses.js\n; wait addresses-ok",
        r"sleep 0.2; serial node /sd/scripts/idle.js &\n; wait \[1\] \d+; sleep 2; serial logs %1\n; wait idle-ready",
        # A network listener with sync-only files needs no launcher or FS thread.
        r"sleep 0.2; serial ps -p\n; waitnew \d+\s+\d+\s+run\s+1\s+\d+\s+\d+\.\d+\s+\S+\s+node\r?\n",
        r"sleep 0.2; serial kill %1\n; sleep 0.3; serial jobs\n; wait killed\(130\)",
        r"sleep 0.2; serial cat /sd/idle-stage.txt\n; waitnew original",
        r"sleep 0.2; serial node /sd/scripts/idle.js\n; waitnew idle-ready; sleep 0.4; serialhex 03",
        r"sleep 0.3; serial netstat\n; wait sockets: tcp 0 udp 0; sleep 0.3",
    ]
    if args.pv:
        # Record the link's baseline allocations before starting a VM.
        steps[0] = r"wait boot complete; sleep 1; serial netstat\n; wait pbuf pool; sleep 0.2; serial node /sd/scripts/echo.js\n; wait echo-ok 3"
        steps.insert(-2,r"sleep 0.2; serial node /sd/scripts/pv.mjs\n; wait multicast-pv-ok 10.0.2.")
        steps.insert(-2,r"sleep 0.2; serial node /sd/scripts/dns.mjs\n; wait dns-ok")
    if args.trace:
        steps.insert(-2, r"sleep 0.2; serial logs %1\n; waitnew node io: waits=1 deadlines=0 active_after_close=0; waitnew released_remaining=0")
        steps.insert(-1, "waitnew node io: waits=1 deadlines=0 active_after_close=0")
    if args.typescript:
        # The second tsc uses exclusive creation of the same output, so it
        # also checks that a stopped compiler did not publish a result.
        steps += [r"serial tsc /sd/scripts/demo.ts /sd/out.js &\n; waitnew \[2\] \d+; sleep 0.3",
                  r"serial kill %2\n; sleep 0.5; serial jobs\n; waitnew \[2\]\s+\d+\s+killed\(130\)",
                  r"sleep 0.2; serial tsc /sd/scripts/demo.ts /sd/out.js\n; waitnew JavaScript saved",
                  r"sleep 0.2; serial node /sd/out.js\n; wait compiled-ok 4 127.0.0.1 hello; sleep 0.3"]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    *(["--net","--net-link-up","--ssh-port","0"] if args.pv else []),
                    "--sd", card, "--timeout", "55" if args.typescript else "24",
                    "--run", "; ".join(steps)], check=True)
    print("Verified UDP, concurrent TCP, backpressure, UTF-8, refused connection and idle cancellation")
