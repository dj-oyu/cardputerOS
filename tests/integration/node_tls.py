"""Disposable credentials and loopback only. Requires Python cryptography."""
import argparse
import gzip
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, rsa
from cryptography.x509.oid import NameOID

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--public-bundle", type=Path)
parser.add_argument("--typescript", action="store_true")
args = parser.parse_args()
build = args.B
now = datetime.now(timezone.utc)
day = timedelta(days=1)
pem = serialization.Encoding.PEM


def issue(name, issuer=None, expired=False, key=None):
    key = key or ec.generate_private_key(ec.SECP256R1())
    cn = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, name)])
    cert = (x509.CertificateBuilder().subject_name(cn)
            .issuer_name(issuer[0].subject if issuer else cn)
            .public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(now - 4*day).not_valid_after(now - day if expired else now + 3*day)
            .add_extension(x509.BasicConstraints(ca=not issuer, path_length=None), critical=True))
    if issuer:
        cert = cert.add_extension(x509.SubjectAlternativeName([x509.DNSName(name)]), critical=False)
    return cert.sign(issuer[1] if issuer else key, hashes.SHA256()), key


def credentials(pair):
    cert, key = pair
    return {"cert": cert.public_bytes(pem).decode(),
            "key": key.private_bytes(pem, serialization.PrivateFormat.PKCS8,
                                      serialization.NoEncryption()).decode()}


with tempfile.TemporaryDirectory(dir=build) as temp:
    root = Path(temp)
    card = root / "tls.img"
    sd = root / "tools/node"
    shutil.copytree("lib/node/sd", sd)
    shutil.copy("tests/integration/node_async.js", sd / "async.js")
    shutil.copy("tests/integration/node_https_pool.js", sd / "https-pool.js")
    shutil.copy("tests/integration/node_ws.js", sd / "ws-test.js")
    shutil.copy("tests/integration/node_stream.js", sd / "download-test.js")
    shutil.copy("tests/integration/node_upload.mjs", sd / "upload.mjs")
    (sd / "fixture.gz").write_bytes(gzip.compress(b"\xa5" * 3145728, mtime=0))
    (sd / "file-upload.js").write_text("""
import {openAsBlob} from "node:fs";
import http from "node:http";
const file=await openAsBlob("/sd/download.bin",{type:"application/octet-stream"});
const server=http.createServer((req,res)=>{
    let size=0;
    req.on("data",block=>{
        if(block.some(value=>value!==165)) throw Error("blob data");
        size+=block.length;
    });
    req.on("end",()=>{
        if(size!==3145728 || Number(req.headers["content-length"])!==size ||
           req.headers["content-type"]!==file.type) throw Error("blob headers");
        res.end("ok");
    });
});
await new Promise(ok=>server.listen(0,ok));
try {
    const response=await fetch("http://localhost:"+server.address().port,{method:"POST",body:file});
    if(await response.text()!=="ok") throw Error("blob upload");
} finally { server.close(); }
console.log("blob-upload-ok");
""")
    (sd / "web-gzip.js").write_text("""
import fs from "node:fs/promises";
const input=await fs.open("/sd/tools/node/fixture.gz");
const path="/sd/web-unpacked.bin";
await fs.writeFile(path,"old");
const broken=(await fs.readFile("/sd/tools/node/fixture.gz")).subarray(0,-5);
try {
    await fs.writeFile(path,new Response(broken).body.pipeThrough(new DecompressionStream("gzip")));
    throw Error("accepted truncation");
} catch (error) {
    if(error.code!=="Z_BUF_ERROR" || await fs.readFile(path,"utf8")!=="old") throw error;
}
const stream=input.readableWebStream({autoClose:true}).pipeThrough(new DecompressionStream("gzip"));
await fs.writeFile(path,stream);
if(input.fd!==-1 || stream.locked) throw Error("stream still open");
console.log("web-gzip-saved");
""")
    (sd / "gzip-test.js").write_text("""
import fs from "node:fs/promises";
import {createWriteStream} from "node:fs";
import {createGunzip} from "node:zlib";
import {pipeline} from "node:stream/promises";
import http from "node:http";
const data = await fs.readFile("/sd/tools/node/fixture.gz");
const server = http.createServer((req,res) => {
    if (req.url === "/auto") res.writeHead(200, {"Content-Encoding":"gzip"});
    res.end(data);
});
await new Promise(ok => server.listen(0,ok));
try {
    const response = await fetch("http://localhost:" + server.address().port);
    await pipeline(response.body, createGunzip({maxOutputLength:3145728}),
                   createWriteStream("/sd/download.bin"));
    const auto = await fetch("http://localhost:" + server.address().port + "/auto");
    await fs.writeFile("/sd/auto.bin", auto.body);
} finally { server.close(); }
console.log("gzip-saved");
""")
    (sd / "verify.js").write_text("""
import fs from "node:fs/promises";
const path = process.argv[2] || "/sd/download.bin";
const data = await fs.readFile(path);
if (data.length !== 3145728 || data.some(x => x !== 165)) throw Error("corrupt");
await fs.unlink(path);
console.log("stream-verified");
""")
    ca = issue("Testing CA")
    other = issue("Another CA")
    rsa_leaf = issue("localhost", other, key=rsa.generate_private_key(public_exponent=65537, key_size=2048))
    leaf = issue("localhost", ca)
    bundle = args.public_bundle.read_bytes() if args.public_bundle else b""
    (sd / "ca.pem").write_bytes(bundle + b"\n" + ca[0].public_bytes(pem))
    (sd / "server.pem").write_text(credentials(leaf)["cert"])
    (sd / "server.key").write_text(credentials(leaf)["key"])
    (sd / "renewed.pem").write_bytes(issue("localhost", ca, key=leaf[1])[0].public_bytes(pem))
    (sd / "other.pem").write_bytes(other[0].public_bytes(pem))
    (sd / "good.pem").write_bytes(ca[0].public_bytes(pem))
    (sd / "bad.pem").write_text("invalid")
    revoked = (x509.RevokedCertificateBuilder().serial_number(leaf[0].serial_number)
               .revocation_date(now - day).build())
    crl = (x509.CertificateRevocationListBuilder().issuer_name(ca[0].subject)
           .last_update(now - day).next_update(now + day).add_revoked_certificate(revoked)
           .sign(ca[1], hashes.SHA256()))
    (sd / "revoked.crl").write_bytes(crl.public_bytes(pem))
    js = """
import tls from "node:tls";
import {setTimeout as sleep} from "node:timers/promises";
const server = tls.createServer({}, peer => {
    peer.on("error", () => {});
    peer.on("data", b => peer.write(b));
});
await new Promise(ok => server.listen(0, ok));
let ticks = 0;
const interval = setInterval(() => ticks++, 2);
function probe(options = {}, srv = server) {
    return new Promise(resolve => {
        const c = tls.connect({port:srv.address().port, host:"localhost", ...options});
        c.on("error", e => resolve(e.code));
        let total = 0;
        c.on("data", b => { total += b.length; });
        c.on("end", () => resolve(total));
        c.on("secureConnect", () => c.end(new Uint8Array(32768).fill(42)));
    });
}
console.log("verified", await probe());
console.log("wrong-name", await probe({servername:"other.test"}));
const old = tls.createServer(EXPIRED, peer => peer.end());
await new Promise(ok => old.listen(0, ok));
console.log("expired", await probe({},old));
old.close();
const custom = tls.createServer(RSA_PAIR, peer => {
    peer.on("error", () => {});
    peer.on("data", b => peer.write(b));
});
await new Promise(ok => custom.listen(0, ok));
console.log("private-ca", await probe({ca:PRIVATE_CA}, custom));
custom.close();
for (const [file, expected] of [["other","CERT_UNTRUSTED"],["bad","ERR_TLS_TRUST_STORE"],
                                 ["good",32768],["revoked","CERT_REVOKED"],["renewed",32768]]) {
    console.log("replace",file);
    let result;
    for (let i=0; i<25; i++) {
        await sleep(150);
        result = await probe();
        if (result === expected) break;
    }
    console.log("observed",file,result);
    if (result !== expected) throw Error(file);
}
server.close();
clearInterval(interval);
if (ticks) console.log("rotation-ok");
""".replace("EXPIRED", json.dumps(credentials(issue("localhost", ca, True))))
    js = js.replace("RSA_PAIR", json.dumps(credentials(rsa_leaf))).replace(
        "PRIVATE_CA", json.dumps(other[0].public_bytes(pem).decode()))
    (sd / "probe.js").write_text(js)
    (sd / "web.js").write_text("""
import http from "node:http";
import https from "node:https";
import tls from "node:tls";
import net from "node:net";
import {setTimeout as sleep} from "node:timers/promises";
const stalled = net.createServer(peer => peer.on("error", () => {}));
await new Promise(ok => stalled.listen(0, ok));
const hello = new Promise(ok => stalled.once("connection", peer => peer.once("data", ok)));
const handshake = new AbortController();
const handshaking = tls.connect({port:stalled.address().port,signal:handshake.signal});
const reason = Error("cancel handshake");
let failure;
handshaking.on("error", e => { failure = e; });
const closed = new Promise(ok => handshaking.once("close", ok));
await hello;
async function exercise(web, scheme) {
    const server = web.createServer({}, (req, res) => {
        let body = "";
        req.setEncoding("utf8");
        req.on("data", chunk => body += chunk);
        req.on("end", async () => {
            await sleep(5);
            if (req.url === "/fixed") return res.end("ok");
            res.writeHead(201, {"X-Method":req.method});
            res.write("prefix:");
            res.end(body);
        });
    });
    server.on("clientError", e => console.log("server-error", e));
    server.on("tlsClientError", e => console.log("tls-error", e));
    await new Promise(ok => server.listen(0, ok));
    const url = scheme + "://localhost:" + server.address().port;
    const data = "日本語!".repeat(2000);
    function request(fixed) {
        return new Promise((resolve, reject) => {
            const read = res => {
                let body = "";
                res.setEncoding("utf8");
                res.on("data", chunk => body += chunk);
                res.on("end", () => {
                    if (fixed ? body !== "ok" : res.statusCode !== 201 || res.headers["x-method"] !== "POST" ||
                        body !== "prefix:" + data) reject(Error("bad body " + body.length));
                    else resolve();
                });
            };
            if (fixed) return web.get(url + "/fixed", read).on("error", reject);
            const req = web.request(url + "/chunked", {method:"POST"}, read);
            req.on("error", reject);
            req.write(data.slice(0, 5000));
            req.end(data.slice(5000));
        });
    }
    await Promise.all([request(true), request(false)]);
    async function* chunks(){
        yield data.slice(0,100);
        yield new TextEncoder().encode(data.slice(100));
    }
    const upload=await fetch(url+"/upload",{method:"POST",duplex:"half",body:chunks()});
    if(await upload.text()!=="prefix:"+data)throw Error("bad streamed upload");
    console.log(scheme+"-upload-ok");
    server.close();
    console.log(scheme + "-ok");
}
await exercise(http, "http");
await exercise(https, "https");
handshake.abort(reason);
if (!await closed || failure?.code !== "ABORT_ERR" || failure.cause !== reason ||
    handshaking.authorized) throw Error("TLS handshake cancellation");
stalled.close();
console.log("web-ok");
""", encoding="utf-8")
    (sd / "web.ts").write_text("""
import https from "node:https";
import {readFile, writeFile} from "node:fs/promises";
const agent: import("node:https").Agent = new https.Agent({keepAlive:true,maxFreeSockets:1,maxSockets:1,maxTotalSockets:1});
const server = https.createServer({}, (req, res) => {
    if(req.method!=="POST")return res.end(req.url);
    let size=0;
    req.on("data",chunk=>{size+=chunk.length;});
    req.on("end",()=>res.end(String(size)));
});
server.listen(0, async () => {
    const port = server.address()!.port;
    for (let i=0;i<2;i++) await new Promise<void>((resolve,reject)=>{
        const req = https.get({host:"localhost",port,agent},res=>{
            res.on("data",()=>{});
            res.on("end",()=>req.reusedSocket===(i===1)?resolve():reject(Error("typed reuse")));
        });
        req.on("error",reject);
    });
    await Promise.all([0,1].map(()=>new Promise<void>((resolve,reject)=>{
        https.get({host:"localhost",port,agent},res=>{
            res.on("data",()=>{});
            res.on("end",()=>agent.totalSocketCount===1?resolve():reject(Error("agent limit")));
        }).on("error",reject);
    })));
    agent.destroy();
    const response = await fetch("https://localhost:" + port + "/typed");
    if (!response.ok || !response.body) throw Error("status");
    await writeFile("/sd/typed", response.body);
    const again = await fetch("https://localhost:" + port + "/typed");
    if(!again.body) throw Error("empty response");
    let length = 0;
    for await (const chunk of again.body) length += chunk.byteLength;
    if (length !== 6) throw Error("bad iterator");
    const body=new Response("upload").body!;
    const request=new Request("https://localhost:"+port+"/post",{method:"POST",duplex:"half",body});
    const mode:"half"=request.duplex;
    if(await (await fetch(request)).text()!=="6")throw Error("typed upload "+mode);
    const value: string = await readFile("/sd/typed", "utf8");
    console.log("typed", value);
    server.close();
});
""")
    extra = ["--extra", f"{build / 'tools/typescript'}=tools/typescript"] if args.typescript else []
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", f"{sd}=tools/node", *extra], check=True)
    steps = [r"wait boot complete; sleep 1; serial app terminal\n; sleep 1",
             r"serial node /sd/tools/node/https-pool.js\n; wait https-pool-ok; sleep 0.5",
             r"serial node /sd/tools/node/ws-test.js\n; wait ws-ok; wait wss-ok; sleep 0.5",
             r"serial node /sd/tools/node/async.js\n; wait async-ok; sleep 0.5",
             r"serial node --memory-limit-mib=2 /sd/tools/node/upload.mjs\n; wait stream-upload-ok; sleep 0.4",
             r"serial node --memory-limit-mib=2 /sd/tools/node/download-test.js\n; wait stream-saved; sleep 0.4",
             r"serial node /sd/tools/node/verify.js\n; wait stream-verified; sleep 0.4",
             r"serial node --memory-limit-mib=2 /sd/tools/node/gzip-test.js\n; wait gzip-saved; sleep 0.4",
             r"serial node --memory-limit-mib=2 /sd/tools/node/file-upload.js\n; wait blob-upload-ok; sleep 0.4",
             r"serial node --memory-limit-mib=2 /sd/tools/node/web-gzip.js\n; wait web-gzip-saved; sleep 0.4",
             r"serial node /sd/tools/node/verify.js /sd/web-unpacked.bin\n; wait stream-verified; sleep 0.4",
             r"serial node /sd/tools/node/verify.js /sd/auto.bin\n; wait stream-verified; sleep 0.4",
             r"serial node /sd/tools/node/verify.js\n; wait stream-verified; sleep 0.4",
             r"serial node /sd/tools/node/web.js\n; wait web-ok; sleep 0.4",
             # Serial activity does not reset display idle time. Wake the
             # terminal before typing the first trust-store replacement so
             # the wake key cannot consume the 'm' of 'mv'.
             r"key ENTER; sleep 0.4; serial node /sd/tools/node/probe.js\n; wait verified 32768",
             "wait wrong-name ERR_TLS_CERT_ALTNAME_INVALID; wait expired CERT_DATE_INVALID; wait private-ca 32768"]
    for name in ("other", "bad", "good", "revoked", "renewed"):
        ext = "crl" if name == "revoked" else "pem"
        target = "server" if name == "renewed" else "ca"
        steps.append(f"wait replace {name}; type mv tools/node/{name}.{ext} tools/node/{target}.{ext}; key ENTER")
    steps.append("wait rotation-ok; sleep 0.4; serial netstat\\n; wait sockets: tcp 0; sleep 0.2")
    if args.typescript:
        steps += [r"serial tsc /sd/tools/node/web.ts /sd/web.js\n; wait JavaScript saved",
                  r"sleep 0.3; serial node /sd/web.js\n; wait typed /typed; sleep 0.4"]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "160" if args.typescript else "115",
                    "--run", "; ".join(steps)], check=True)
