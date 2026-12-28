import udp,{createSocket} from "node:dgram";
import {once} from "node:events";
function check(v,what){ if (!v) throw Error(what); }
const server = createSocket("udp4",(data,from)=>{
    check(Buffer.isBuffer(data) && from.family==="IPv4" && from.address==="127.0.0.1" &&
          from.size===data.length,"sender");
    server.send(data,from.port,from.address);
});
server.bind(0,"127.0.0.1");
await once(server,"listening");
const {port} = server.address();
check(port>0,"ephemeral");
const conflict = udp.createSocket("udp4");
conflict.bind(port,"127.0.0.1");
const [bindError] = await once(conflict,"error");
check(bindError.code==="EADDRINUSE","duplicate "+bindError);
conflict.close();
const client = createSocket("udp4");
async function echo(message,expected,...args) {
    const response=once(client,"message");
    const n = await new Promise((resolve,reject)=>{
        client.send(message,...args,(err,count)=>err?reject(err):resolve(count));
    });
    const [data,info] = await response;
    check(info.port===port && n===expected.length && data.equals(expected),"payload");
}
await echo(["abc",new Uint8Array([100])],Buffer.from("abcd"),port,"localhost");
await echo("abcd",Buffer.from("bc"),1,2,port,"127.0.0.1");
await echo(Buffer.alloc(0),Buffer.alloc(0),port);
client.connect(port,"localhost");
await once(client,"connect");
check(client.remoteAddress().port===port,"remote");
// A connected UDP socket accepts only packets from the selected peer.
const other = createSocket("udp4");
await new Promise((ok,fail)=>other.send("unexpected",client.address().port,"127.0.0.1",
    e=>e?fail(e):ok()));
other.close();
await echo(new DataView(new Uint8Array([1,2,3]).buffer,1,2),Buffer.from([2,3]));
await echo("abc",Buffer.from("bc"),1,2);
const oversized = await new Promise(resolve=>client.send(Buffer.alloc(65508),resolve));
check(oversized.code==="EMSGSIZE","oversized");
client.disconnect();
await echo("again",Buffer.from("again"),port);
const closed = once(client,"close");
client.close();
await closed;
server.close();
const receiver=createSocket("udp4");
receiver.bind(0,"127.0.0.1");
await once(receiver,"listening");
const delivered=once(receiver,"message");
const sender=createSocket("udp4");
let sent=false;
sender.send("final",receiver.address().port,"localhost",(e,n)=>{sent=!e && n===5;});
check(sender.getSendQueueSize()===5 && sender.getSendQueueCount()===1,"queued send");
const done=once(sender,"close");
sender.close();
await done;
check(sent && (await delivered)[0].toString()==="final","close drains");
receiver.close();
const ctrl=new AbortController(), aborted=createSocket({type:"udp4",signal:ctrl.signal});
const cancelled=once(aborted,"close");
aborted.bind(0);
ctrl.abort();
await cancelled;
const listening=createSocket("udp4");
listening.bind(0,"127.0.0.1");
await once(listening,"listening");
const burst=createSocket("udp4");
const messages=[];
const complete=new Promise(resolve=>listening.on("message",data=>{
    messages.push(data);
    if (messages.length===8) resolve();
}));
for(let i=0;i<8;i++) burst.send(Buffer.from([i]),listening.address().port,"127.0.0.1");
await complete;
check(messages.every((data,i)=>data.length===1 && data[0]===i),"retained packets");
burst.close();
listening.close();
const group="239.42.3.1", iface="127.0.0.1";
const subscribers=[[],[]];
const pair=subscribers.map(log=>createSocket({type:"udp4",reuseAddr:true},(data,from)=>{
    check(from.address===iface,"multicast source");
    log.push(data.toString());
}));
const [a,b]=pair;
a.bind(0);
await once(a,"listening");
const shared=a.address().port;
b.bind(shared);
await once(b,"listening");
for (const s of pair) s.addMembership(group,iface);
for (const [attempt,expected] of [
    [()=>a.addMembership(group,iface),"EADDRINUSE"],
    [()=>b.addMembership("192.0.2.1",iface),"EINVAL"],
    [()=>a.setMulticastInterface("192.0.2.1"),"ENODEV"],
    [()=>a.setMulticastTTL(256),"EINVAL"],
]) {
    let code;
    try { attempt(); } catch(e) { code=e.code; }
    check(code===expected,"multicast error "+expected+" got "+code);
}
const publisher=createSocket("udp4");
publisher.setMulticastInterface(iface);
check(publisher.setTTL(64)===64 && publisher.setMulticastTTL(2)===2,"ttl");
const publish=body=>new Promise((resolve,reject)=>
    publisher.send(body,shared,group,e=>e?reject(e):resolve()));
const both=Promise.all(pair.map(s=>once(s,"message")));
await publish("both");
await both;
a.dropMembership(group,iface);
check(!publisher.setMulticastLoopback(false),"loop disabled");
await publish("hidden");
publisher.setMulticastLoopback(true);
const remaining=once(b,"message");
await publish("second");
await remaining;
check(subscribers[0].join()==="both" && subscribers[1].join()==="both,second","membership isolation");
a.close();
b.close();
publisher.close();
// More distinct joins than the IGMP pool can hold. Close must leave each one.
for (let i=1;i<=20;i++) {
    const sock=createSocket("udp4");
    sock.addMembership("239.42.4."+i,iface);
    const closed=once(sock,"close");
    sock.close();
    await closed;
}
console.log("multicast-ok");
console.log("udp-ok");
