from datetime import datetime, timedelta, timezone
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID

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


def revoke(ca, leaf):
    revoked = (x509.RevokedCertificateBuilder().serial_number(leaf[0].serial_number)
               .revocation_date(now - day).build())
    return (x509.CertificateRevocationListBuilder().issuer_name(ca[0].subject)
            .last_update(now - day).next_update(now + day).add_revoked_certificate(revoked)
            .sign(ca[1], hashes.SHA256())).public_bytes(pem)


def rotation(sd, public_bundle=None):
    import json
    from cryptography.hazmat.primitives.asymmetric import rsa

    ca = issue("Testing CA")
    other = issue("Another CA")
    rsa_leaf = issue("localhost", other, key=rsa.generate_private_key(public_exponent=65537, key_size=2048))
    leaf = issue("localhost", ca)
    bundle = public_bundle.read_bytes() if public_bundle else b""
    (sd / "ca.pem").write_bytes(bundle + b"\n" + ca[0].public_bytes(pem))
    (sd / "server.pem").write_text(credentials(leaf)["cert"])
    (sd / "server.key").write_text(credentials(leaf)["key"])
    (sd / "renewed.pem").write_bytes(issue("localhost", ca, key=leaf[1])[0].public_bytes(pem))
    (sd / "other.pem").write_bytes(other[0].public_bytes(pem))
    (sd / "good.pem").write_bytes(ca[0].public_bytes(pem))
    (sd / "bad.pem").write_text("invalid")
    (sd / "revoked.crl").write_bytes(revoke(ca, leaf))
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


def system_roots(sd, certs):
    """Without ca.pem, node trusts the system's certificates (certs/); a ca.pem replaces them."""
    import json
    ca = issue("System CA")
    leaf = issue("localhost", ca)
    (certs / "test-ca.pem").write_bytes(ca[0].public_bytes(pem))
    (sd / "system.crl").write_bytes(revoke(ca, leaf))
    (sd / "system-roots.js").write_text("""
import https from "node:https";
import fs from "node:fs/promises";
const root="/sd/tools/node/";
const agent=new https.Agent({keepAlive:true});
const listen=server=>new Promise(ok=>server.listen(0,()=>ok(server)));
const system=await listen(https.createServer({...PAIR,keepAliveTimeout:30000},(req,res)=>res.end("ok")));
const other=await listen(https.createServer({},(req,res)=>res.end("ok")));
const get=server=>new Promise(ok=>{
    const req=https.get({host:"localhost",port:server.address().port,agent},res=>{
        res.on("data",()=>{});
        res.on("end",()=>setTimeout(()=>ok(req.reusedSocket?"reused":"new"),50));
    });
    req.on("error",e=>ok(e.code));
});
const expect=async(what,server,want)=>{
    const got=await get(server);
    if(got!==want)throw Error(what+": "+got);
};
await expect("own list only",system,"CERT_UNTRUSTED");
await expect("own list",other,"new");
await fs.rename(root+"ca.pem",root+"ca.off");
try{
    await expect("system list",system,"new");
    await expect("system list, kept",system,"reused");
    await expect("not in the system list",other,"CERT_UNTRUSTED");
    await fs.rename(root+"system.crl",root+"ca.crl");
    await expect("revoked, kept connection",system,"CERT_REVOKED");
    await fs.rename(root+"ca.crl",root+"system.crl");
    await expect("no longer revoked",system,"new");
}finally{ await fs.rename(root+"ca.off",root+"ca.pem"); }
await expect("own list again, kept connection",system,"CERT_UNTRUSTED");
agent.destroy();
system.close();
other.close();
console.log("system-roots-ok");
""".replace("PAIR", json.dumps(credentials(leaf))))


def rotation_steps():
    steps = [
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
    return steps
