// A single inference request. Tool decisions and results stay in the guest.
export const endpoint="/sd/zclaw/inference.json";
export async function infer(cfg,messages,tools,timeout=75000){
    if(!/^https?:\/\/[^?#]+\/chat\/completions$/.test(cfg.url)||!cfg.model)
        throw Error("Invalid inference endpoint");
    if(cfg.key&&!cfg.url.startsWith("https://")&&!cfg.privateTest)
        throw Error("Use HTTPS with a key");
    const response=await fetch(cfg.url,{method:"POST",headers:{"Content-Type":"application/json",...(cfg.key?{"x-api-key":cfg.key}:{})},
        body:JSON.stringify({model:cfg.model,messages,tools,temperature:0,max_tokens:2048,chat_template_kwargs:{enable_thinking:false}}),
        redirect:"error",signal:AbortSignal.timeout(timeout)});
    if(!response.ok)throw Error("HTTP "+response.status);
    return response.json();
}
