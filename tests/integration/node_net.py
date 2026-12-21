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
args = parser.parse_args()
build = args.B
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "net.img"
    files = Path(tmp) / "scripts"
    files.mkdir()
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
            Promise.resolve().then(() => { micro = true; });
            if (c.write(new Uint8Array(131072).fill(i))) throw Error("missing backpressure");
            c.end();
        });
        c.on("drain", () => drained = true);
        c.on("data", data => {
            if (!micro || data.some(byte => byte !== i)) throw Error("payload corrupted");
            total += data.length;
        });
        c.on("end", () => {
            if (!drained || total !== 131072) throw Error("incomplete " + total);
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
    setTimeout(() => peer.end(new Uint8Array([0x97,0xa5])), 10);
});
s.listen(0, () => {
    let received = "";
    const c = connect(s.address().port).setEncoding("utf8");
    c.on("data", text => received += text);
    c.on("end", () => {
        if (received !== "日") throw Error("bad UTF-8");
        s.close();
        console.log("utf8-ok");
    });
});
""", encoding="utf-8")
    (files / "idle.js").write_text("""
import net from "node:net";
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
    await sleep(50);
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
import {connect, createServer} from "node:net";
const {address, family} = await lookup("localhost");
const server = createServer(socket => socket.end("hello"));
server.listen(0, address, () => {
    const client = connect(server.address()!.port, address);
    client.on("data", data => console.log("lookup-ok", family, address, data.toString()));
    client.on("end", () => server.close());
});
"""
    (files / "demo.ts").write_text(demo.replace("lookup-ok", "compiled-ok"))
    (files / "demo.js").write_text(demo.replace("!.port", ".port"))
    extra = ["--extra", f"{build / 'tools/typescript'}=tools/typescript"] if args.typescript else []
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", "lib/node/sd=tools/node",
                    "--extra", f"{files}=scripts", *extra], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial node /sd/scripts/echo.js\n; wait echo-ok 3",
        r"sleep 0.2; serial node /sd/scripts/duplex.js\n; wait duplex-ok",
        r"sleep 0.2; serial node /sd/scripts/text.js\n; wait utf8-ok",
        r"sleep 0.2; serial node /sd/scripts/refused.js\n; wait refused ECONNREFUSED",
        r"sleep 0.2; serial node /sd/scripts/demo.js\n; wait lookup-ok 4 127.0.0.1 hello",
        r"sleep 0.2; serial node /sd/scripts/idle.js\n; wait idle-ready; sleep 0.4; serialhex 03",
        r"sleep 0.3; serial netstat\n; wait sockets: tcp 0; sleep 0.3",
    ]
    if args.trace:
        steps.insert(-1, "wait node io: waits=1 deadlines=0 active_after_close=0")
    if args.typescript:
        steps += [r"serial tsc /sd/scripts/demo.ts /sd/out.js\n; wait JavaScript saved",
                  r"sleep 0.2; serial node /sd/out.js\n; wait compiled-ok 4 127.0.0.1 hello; sleep 0.3"]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "55" if args.typescript else "24",
                    "--run", "; ".join(steps)], check=True)
    print("Verified concurrent TCP, backpressure, UTF-8, refused connection and idle cancellation")
