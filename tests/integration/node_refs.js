import net from "node:net";
import tls from "node:tls";
import {createSocket} from "node:dgram";

let stage = 0;
const udp = createSocket("udp4").unref();
const server = net.createServer(peer => {
    peer.unref().unref();
    peer.on("error",()=>{});
    if (!stage) peer.write("ready");
});
server.unref().listen(0,()=>{
    const port = server.address().port;
    server.unref().unref();
    const client = new net.Socket().unref().ref().connect(port);
    client.on("data",()=>{
        stage = 1;
        udp.bind(0,()=>{
            udp.ref().ref();
            client.unref().unref();
            setTimeout(()=>{
                stage = 2;
                udp.unref().unref();
                // No TLS reply. The handshake deadline must not prolong VM life.
                tls.connect(port,"127.0.0.1").unref().on("error",()=>{});
            },30).unref();
        });
    });
}).ref().ref();
process.on("beforeExit",()=>{
    if (stage === 2) {
        stage = 3;
        server.ref();
        setTimeout(()=>server.unref(),20).unref();
    } else if (stage === 3) console.log("refs-ok");
    else throw Error("early exit "+stage);
});
