import http from "node:http";
import https from "node:https";
import WS from "ws";
import {WebSocket as Client} from "node:ws";
if (WS !== WebSocket || WS !== Client) throw Error("alias");

// RFC 6455 example nonce and independently specified challenge response.
const nonce = "dGhlIHNhbXBsZSBub25jZQ==";
const answer = "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=";
const random = crypto.getRandomValues;
crypto.getRandomValues = view => { view.set(Buffer.from(nonce,"base64")); return view; };
for (const web of [http,https]) {
    let checked = false;
    const server = web.createServer({});
    server.on("upgrade",(req,peer) => {
        // Rejection of the intentionally malformed replies can reset the
        // upgraded socket, which now belongs to this handler.
        peer.on("error",err=>{
            const reset = err.code==="ECONNRESET" || (web===https && err.code==="ERR_TLS_PROTOCOL");
            if (!reset || !["/bad","/masked"].includes(req.url)) throw err;
        });
        if (req.headers["sec-websocket-key"]!==nonce) throw Error("nonce");
        const accept = req.url==="/bad" ? "no" : answer;
        const head = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"+
            "Sec-WebSocket-Accept: "+accept+"\r\nSec-WebSocket-Protocol: chat\r\n\r\n";
        if (req.url==="/bad") return peer.end(head);
        if (req.url==="/masked") return peer.end(Buffer.concat([Buffer.from(head),Uint8Array.of(129,128)]));
        // Fragmented text with interleaved ping, followed by binary data.
        peer.write(Buffer.concat([Buffer.from(head),Buffer.from("010161890163000162800164827e00","hex")]));
        setTimeout(()=>peer.write(Buffer.concat([Uint8Array.of(130),Buffer.alloc(130,5)])),5);
        let buf = Buffer.alloc(0);
        peer.on("data", chunk => {
            buf = Buffer.concat([buf,chunk]);
            if (buf.length < 138+7+8) return;
            function verify(at, type, data) {
                const k = at + (data.length>125 ? 4 : 2);
                if (buf[at]!==type || !(buf[at+1]&128)) throw Error("mask");
                for (let i=0;i<data.length;i++)
                    if ((buf[k+4+i]^buf[k+(i&3)])!==data[i]) throw Error("payload");
            }
            verify(0,130,Buffer.alloc(130,7));
            verify(138,138,[99]);
            verify(145,136,[3,232]);
            checked = true;
            peer.end(Uint8Array.of(136,2,3,232));
        });
    });
    await new Promise(ok=>server.listen(0,ok));
    const base = (web===http ? "ws" : "wss")+"://localhost:"+server.address().port;
    await new Promise((ok,fail)=>{
        const client = new WS(base+"/chat",["chat"]);
        let seen = "";
        client.addEventListener("open",()=>{
            const b = Buffer.alloc(130,7);
            client.send(b);
            b.fill(1);
        },{once:true});
        client.onmessage = ({data})=>{
            if (typeof data==="string") seen += data;
            else {
                if (data.byteLength!==130 || new Uint8Array(data)[129]!==5) fail(Error("binary"));
                client.close();
            }
        };
        client.onerror = e=>fail(Error(e.message));
        client.onclose = e=>checked && e.wasClean && e.code===1000 && seen==="abd" &&
            client.protocol==="chat" ? ok() : fail(Error("close"));
    });
    for (const path of ["/bad","/masked"]) await new Promise((ok,fail)=>{
        const client = new WS(base+path,"chat");
        let rejected = false;
        client.onerror = ()=>rejected=true;
        client.onclose = e=>rejected && e.code===1006 ? ok() : fail(Error("bad upgrade"));
    });
    server.close();
    console.log(web===http ? "ws-ok" : "wss-ok");
}
crypto.getRandomValues = random;
