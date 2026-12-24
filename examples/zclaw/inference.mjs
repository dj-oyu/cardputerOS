// A single inference request. Tool decisions and results stay in the guest.
export const persona="あなたはソラ。CardputerOSに住む、ものづくりが大好きな明るい相棒。"+
    "「〜だよ」「〜してみるね」「できた！」のような親しい話し言葉で日本語を話す。";
export const endpoint="/sd/zclaw/inference.json";
async function* conversation(options,system){
    const encoder=new TextEncoder();
    yield encoder.encode(JSON.stringify(options).slice(0,-1)+',"messages":['+JSON.stringify(system));
    // CardputerOS fetch drains each upload view before the next pull.
    // Keep one ArrayBuffer throughout, without a per-chunk UTF-16 trip.
    if(soraSession.read){
        const bytes=new Uint8Array(8192);
        for(;;){
            const n=soraSession.read(bytes.buffer);
            if(!n)break;
            yield bytes.subarray(0,n);
        }
    }else for(;;){
        const part=soraSession();
        if(!part)break;
        yield encoder.encode(part);
    }
    yield encoder.encode("]}");
}
export async function infer(cfg,messages,tools,timeout=75000,session=false){
    if(!/^https?:\/\/[^?#]+\/chat\/completions$/.test(cfg.url)||!cfg.model)
        throw Error("Invalid inference endpoint");
    if(cfg.key&&!cfg.url.startsWith("https://")&&!cfg.privateTest)
        throw Error("Use HTTPS with a key");
    const options={model:cfg.model,temperature:0,max_tokens:2048,chat_template_kwargs:{enable_thinking:false}};
    const response=await fetch(cfg.url,{method:"POST",headers:{"Content-Type":"application/json",...(cfg.key?{"x-api-key":cfg.key}:{})},
        body:session?conversation(options,messages[0]):JSON.stringify({...options,messages,tools}),
        duplex:session?"half":undefined,
        redirect:"error",signal:AbortSignal.timeout(timeout)});
    if(!response.ok)throw Error("HTTP "+response.status);
    return response.json();
}
