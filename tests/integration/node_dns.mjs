import dns, {lookup,promises} from "node:dns";
import dnsPromises from "dns/promises";
import {createRequire} from "node:module";
import {createSocket} from "node:dgram";
import {once} from "node:events";
import assert from "node:assert/strict";
import net from "node:net";
import {promisify} from "node:util";
const require = createRequire("/sd/scripts/dns.mjs");
assert.equal(require("dns"),dns);
assert.equal(require("node:dns/promises"),promises);
assert.equal(dnsPromises,promises);
assert.deepEqual(dns.getServers(),["127.0.0.1"]);
dns.setDefaultResultOrder("ipv4first");
assert.equal(promises.getDefaultResultOrder(),"ipv4first");
assert.throws(()=>lookup("host", {all:1},()=>{}),{code:"ERR_INVALID_ARG_TYPE"});
assert.throws(()=>lookup("host\0name",()=>{}),{code:"ERR_INVALID_ARG_VALUE"});
assert.throws(()=>promises.lookup("host",{family:5}),{code:"ERR_INVALID_ARG_VALUE"});
assert.throws(()=>lookup("host"),{code:"ERR_INVALID_ARG_TYPE"});
assert.equal(net.isIP("::ffff:127.0.0.1"),6);
assert.equal(net.isIP("999.2.3.4"),0);
assert.equal(net.isIP("192.0.2.5"),4);
let synchronous=true;
const literal = new Promise((resolve,reject)=>lookup("127.0.0.1",(err,address,family)=>{
    if (err || synchronous || address!=="127.0.0.1" || family!==4) reject(Error("literal"));
    else resolve();
}));
synchronous=false;
await literal;
assert.deepEqual(await promises.lookup("::1"),{address:"::1",family:6});
await assert.rejects(promises.lookup("host.test",6),{code:"EAFNOSUPPORT"});
// Use the same loopback responder and compressed A record as net_selftest.c.
// Return the second answer first. The VM must dispatch timers and UDP while
// both resolver tickets are outstanding.
const server=createSocket("udp4");
server.bind(53,"127.0.0.1");
await once(server,"listening");
const queries=new Set();
const answered=new Set();
let packets=0;
server.on("message",(packet,peer)=>{
    packets++;
    const label=packet.subarray(13,13+packet[12]).toString();
    // lwIP retries on its global DNS timer tick. Drop the first slow
    // packet so this test always covers a retry with the same transaction.
    const key=label+":"+peer.port+":"+packet.readUInt16BE(0);
    const retry=queries.has(key);
    queries.add(key);
    if (label==="slow" && !retry) return;
    if (answered.has(key)) return;
    answered.add(key);
    const missing=label==="missing";
    packet[2]=0x81;
    packet[3]=missing?0x83:0x80;
    packet[7]=missing?0:1;
    const answer=Uint8Array.of(0xc0,12,0,1,0,1,0,0,0,60,0,4,192,0,2,label==="slow"?1:2);
    setTimeout(()=>server.send(missing?packet:[packet,answer],peer.port,peer.address),
        label==="slow"?100:1);
});
try {
    const order=[];
    const slow=promises.lookup("slow.test",{all:true,order:"verbatim"}).then(result=>{
        order.push("slow");
        assert.deepEqual(result,[{address:"192.0.2.1",family:4}]);
    });
    const fast=promisify(lookup)("fast.test",4).then(result=>{
        order.push("fast");
        assert.deepEqual(result,{address:"192.0.2.2",family:4});
    });
    await Promise.all([slow,fast]);
    assert.deepEqual(order,["fast","slow"]);
    assert.equal(queries.size,2);
    assert(packets>queries.size);
    const beforeCache=packets;
    assert.deepEqual(await promisify(lookup)("fast.test",{all:true}),[{address:"192.0.2.2",family:4}]);
    assert.equal(packets,beforeCache);
    await assert.rejects(promisify(lookup)("missing.test"),{
        code:dns.NOTFOUND,hostname:"missing.test",syscall:"getaddrinfo"
    });
    assert.equal(queries.size,3);
    console.log("dns-ok",queries.size,"packets",packets);
} finally {
    server.close();
}
