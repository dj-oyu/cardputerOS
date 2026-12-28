// QEMU diagnostic only. Compare the former Buffer.toString loops with
// the native path on the same VM and input. No wall-clock pass threshold.
const input=Buffer.alloc(32771);
for (let i=0;i<input.length;i++) input[i]=i;
function previous(name) {
    const b=input.subarray(1,input.length-1);
    let out="";
    if (name==="utf16le") {
        for (let i=1;i<b.length;i+=2) out+=String.fromCharCode(b[i-1] | b[i]<<8);
    } else {
        const mask=name==="ascii" ? 127 : 255;
        for (const c of b) out+=String.fromCharCode(c & mask);
    }
    return out;
}
function native(name) { return input.toString(name,1,input.length-1); }
function medianUs(fn,name) {
    const samples=[];
    for (let i=0;i<5;i++) {
        const start=performance.now();
        const result=fn(name);
        result.charCodeAt(result.length-1); // materialize a rope if needed
        samples.push(Math.round((performance.now()-start)*1000));
    }
    return samples.sort((a,b)=>a-b)[2];
}
for (const name of ["ascii","latin1","utf16le"]) {
    if (native(name)!==previous(name)) throw Error(name);
    console.log("text-bench",name,"js-us",medianUs(previous,name),"native-us",medianUs(native,name));
}
console.log("text-bench-ok");
