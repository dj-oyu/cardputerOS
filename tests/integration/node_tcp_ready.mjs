// One listener plus 15 loopback pairs leaves just bit 31 for the final client.
// The server must retry accept when a slot frees, without another incoming SYN.
import net from "node:net";
import {once} from "node:events";

const peers = [], clients = [];
const server = net.createServer(peer => {
    peers.push(peer);
    peer.on("error", () => {}); // intentional abort of idle sockets below
    peer.on("data", bytes => peer.write(bytes));
});
const delay = () => new Promise(resolve => setTimeout(resolve, 15));
server.listen(0, "127.0.0.1");
await once(server, "listening");
function connect() {
    const socket = net.connect(server.address().port, "127.0.0.1");
    clients.push(socket);
    socket.on("error", () => {});
    return socket;
}
for (let i = 0; i < 15; ++i) {
    const accepted = once(server, "connection");
    await Promise.all([accepted, once(connect(), "connect")]);
}
await delay();
let scans = 0;
for (const socket of [...clients.slice(1), ...peers.slice(1)]) {
    const step = socket._step;
    socket._step = function() { scans++; return step.call(this); };
}
const accepted = once(server, "connection");
const last = connect();
await once(last, "connect");
await delay();
if (peers.length !== 15) throw Error("unexpected handle capacity");
clients[0].destroy();
await accepted;
await delay();
// Bit 31 must wake a client even with no locally queued work.
const incoming = once(last, "data");
peers[15].write("remote");
if ((await incoming)[0].toString() !== "remote") throw Error("high bit");
await delay();
// A local write, resume after a notification was
// consumed, and a local end each have to restart processing on their own.
last.pause();
const received = once(last, "data");
last.write("slot32");
await delay();
last.resume();
if ((await received)[0].toString() !== "slot32") throw Error("resume");
const closed = once(last, "close");
last.end();
await closed;
if (scans) throw Error("idle socket dispatch: "+scans);
for (const socket of [...clients, ...peers]) socket.destroy();
await new Promise(resolve => server.close(resolve));
console.log("tcp-ready-ok");
