// A single inference request. Tool decisions and results stay in the guest.
// The end of cfg.url tells the protocol:
//   /chat/completions  the whole conversation is sent every time
//   /responses         OpenAI; the server keeps the conversation (previous_response_id)
//   /messages          Anthropic; a message thread of api.anthropic.com keeps it for up to an hour
//   /interactions      Google Gemini; the server keeps it (previous_interaction_id)
// Where the server keeps it only the new messages are sent, unless cfg.stateless.
import {readFileSync} from "node:fs";
export const speaker=globalThis.zclawName||"ZClaw";
export const persona="あなたは"+speaker+"。CardputerOSに住む、ものづくりが大好きな明るい相棒。"+
    "「〜だよ」「〜してみるね」「できた！」のような親しい話し言葉で日本語を話す。";
export const endpoint="/sd/zclaw/inference.json";
// The server in use: {"server":"openai"} names /sd/zclaw/servers/openai.json. A whole configuration works too.
export function config(id){
    let cfg=id?{server:id}:JSON.parse(readFileSync(endpoint,"utf8"));
    if(cfg.server){
        if(!/^[A-Za-z0-9][A-Za-z0-9._-]{0,47}$/.test(cfg.server))throw Error("Invalid server name");
        cfg=JSON.parse(readFileSync("/sd/zclaw/servers/"+cfg.server+".json","utf8"));
    }
    return cfg;
}
const host=cfg=>/^https?:\/\/([^/]+)/.exec(cfg.url)?.[1].toLowerCase();
const HOSTED=["api.openai.com","generativelanguage.googleapis.com","openrouter.ai"];
// The key goes only to the server of cfg.url, and over plain HTTP only with the user's consent.
export function auth(cfg){
    const {key}=cfg,at=host(cfg),messages=cfg.url.endsWith("/messages"),version=messages?{"anthropic-version":"2026-10-21"}:{};
    if(!key)return version;
    if(!cfg.url.startsWith("https://")&&!cfg.privateTest)throw Error("Use HTTPS with a key");
    if(cfg.url.endsWith("/interactions"))return {"x-goog-api-key":key};
    if(at==="api.anthropic.com")return {"x-api-key":key,...version};
    if(HOSTED.includes(at))return {Authorization:"Bearer "+key,...version};
    return {"x-api-key":key,Authorization:"Bearer "+key,...version};
}
async function* conversation(options,system,field){
    const encoder=new TextEncoder();
    yield encoder.encode(JSON.stringify(options).slice(0,-1)+',"'+field+'":['+JSON.stringify(system));
    // CardputerOS fetch drains each upload view before the next pull.
    // Keep one ArrayBuffer throughout, without a per-chunk UTF-16 trip.
    if(zclawSession.read){
        const bytes=new Uint8Array(8192);
        for(;;){
            const n=zclawSession.read(bytes.buffer);
            if(!n)break;
            yield bytes.subarray(0,n);
        }
    }else for(;;){
        const part=zclawSession();
        if(!part)break;
        yield encoder.encode(part);
    }
    yield encoder.encode("]}");
}
async function post(cfg,body,timeout,more){
    const response=await fetch(cfg.url,{method:"POST",headers:{"Content-Type":"application/json",...auth(cfg),...more},
        body,duplex:typeof body==="string"?undefined:"half",redirect:"error",signal:AbortSignal.timeout(timeout)});
    if(response.ok)return response.json();
    let why="",code="";
    // Google puts the error in an array.
    try{const e=[].concat(await response.json())[0].error;code=e?.details?.error_code??"";why=String(e?.message??e??"").replace(/\s+/g," ").slice(0,160)}catch{}
    throw Object.assign(Error("HTTP "+response.status+(why?" "+why:"")),{status:response.status,code});
}
// Messages of the chat protocol as input items of the Responses API.
function items(messages){
    const out=[];
    for(const m of messages){
        if(m.role==="tool"){out.push({type:"function_call_output",call_id:m.tool_call_id,output:m.content});continue}
        if(Array.isArray(m.content))out.push({role:m.role,content:m.content.map(p=>p.type==="image_url"?
            {type:"input_image",image_url:p.image_url.url}:{type:"input_text",text:p.text})});
        else if(m.content)out.push({role:m.role,content:m.content});
        for(const {id,function:f} of m.tool_calls||[])out.push({type:"function_call",call_id:id,name:f.name,
            arguments:typeof f.arguments==="string"?f.arguments:JSON.stringify(f.arguments)});
    }
    return out;
}
// The answer in the shape of the chat protocol, which the callers read.
function answer(r){
    const reason=r.incomplete_details?.reason,cut=r.status==="incomplete"&&reason==="max_output_tokens";
    if(r.status!=="completed"&&!cut)throw Error(r.error?.message||"Response "+(reason||r.status));
    const parts=(r.output||[]).flatMap(o=>o.type==="message"?o.content:[]);
    const calls=(r.output||[]).filter(o=>o.type==="function_call").map(o=>({id:o.call_id,type:"function",
        function:{name:o.name,arguments:o.arguments}}));
    return {choices:[{message:{role:"assistant",content:parts.map(p=>p.text??p.refusal??"").join(""),
        ...(calls.length?{tool_calls:calls}:{})},finish_reason:cut?"length":calls.length?"tool_calls":"stop"}],
        usage:{prompt_tokens:r.usage?.input_tokens,completion_tokens:r.usage?.output_tokens,total_tokens:r.usage?.total_tokens??0}};
}
// What the server has of a conversation: the last response, and how many of the messages came before it.
const kept=new WeakMap(),bare=new WeakSet();
// The chat of the kernel as messages, for the protocols that need another shape than it streams.
function spoken(){
    let text="",part;
    while((part=zclawSession()))text+=part;
    return JSON.parse("["+text.slice(1)+"]");
}
const parsed=a=>typeof a==="string"?JSON.parse(a||"{}"):a;
const said=content=>typeof content==="string"?[{type:"text",text:content}]:content;
const picture=({image_url:{url}})=>[url,url.slice(5,url.indexOf(";")),url.slice(url.indexOf(",")+1)];

// Anthropic: results and what the user adds go into one message, results first.
const anthropic={
    wire(messages){
        const out=[];
        const add=(role,blocks)=>{
            if(!blocks.length)return;
            if(out.at(-1)?.role===role)out.at(-1).content.push(...blocks);
            else out.push({role,content:blocks});
        };
        for(const m of messages){
            const blocks=said(m.content||"").filter(p=>p.type!=="text"||p.text.trim()).map(p=>{
                if(p.type==="text")return {type:"text",text:p.text};
                const [,media_type,data]=picture(p);
                return {type:"image",source:{type:"base64",media_type,data}};
            });
            if(m.role==="tool")add("user",[{type:"tool_result",tool_use_id:m.tool_call_id,content:m.content||"(empty)"}]);
            else add(m.role,[...blocks,...(m.tool_calls||[]).map(({id,function:f})=>
                ({type:"tool_use",id,name:f.name,input:parsed(f.arguments)}))]);
        }
        return out;
    },
    raw:r=>[{role:"assistant",content:r.content}],
    answer(r){
        if(r.stop_reason==="refusal")throw Error("モデルが回答を断りました "+(r.stop_details?.category??""));
        if(r.stop_reason==="model_context_window_exceeded")throw Error("会話が長すぎます");
        const u=r.usage??{},input=(u.input_tokens??0)+(u.cache_read_input_tokens??0)+(u.cache_creation_input_tokens??0);
        return {text:r.content.filter(b=>b.type==="text").map(b=>b.text).join(""),cut:r.stop_reason==="max_tokens",
            calls:r.content.filter(b=>b.type==="tool_use").map(b=>[b.id,b.name,b.input]),input,output:u.output_tokens??0};
    },
    async send(cfg,state,news,timeout){
        const {system,tools,quiet}=state,effort=cfg.effort==="none"?"low":cfg.effort;
        const options={model:cfg.model,max_tokens:16000,cache_control:{type:"ephemeral"},...(effort?{output_config:{effort}}:{})};
        const beta={"anthropic-beta":"message-threads-2026-08-12"};
        const defs=tools?{tools:tools.map(({function:f})=>({name:f.name,description:f.description,input_schema:f.parameters}))}:{};
        const whole=()=>({...options,...(system?{system}:{}),...defs,messages:state.all(news)});
        // A thread cannot drop its tools: ask for words in a request of its own.
        if(quiet)return {r:await post(cfg,JSON.stringify({...whole(),...(tools?{tool_choice:{type:"none"}}:{})}),timeout)};
        const thread=state.store&&host(cfg)==="api.anthropic.com";
        if(thread&&state.last)try{
            return {r:await post(cfg,JSON.stringify({...options,messages:news,thread:{type:"continue",previous_message_id:state.last}}),timeout,beta),
                delta:true,keeps:true};
        }catch(e){
            if(e.status!==400&&!(e.status===404&&e.code==="thread_not_found"))throw e;
        }
        if(thread)try{
            return {r:await post(cfg,JSON.stringify({...whole(),thread:{type:"create"}}),timeout,beta),keeps:true};
        }catch(e){
            if(e.status!==400)throw e;
            state.store=false;
        }
        return {r:await post(cfg,JSON.stringify(whole()),timeout)};
    }
};

// Gemini: everything is a step.
const gemini={
    wire(messages,names){
        const out=[];
        for(const m of messages){
            if(m.role==="tool"){
                out.push({type:"function_result",call_id:m.tool_call_id,name:names[m.tool_call_id]??"tool",result:[{type:"text",text:m.content||"(empty)"}]});
                continue;
            }
            const content=said(m.content||"").filter(p=>p.type!=="text"||p.text).map(p=>{
                if(p.type==="text")return {type:"text",text:p.text};
                const [,mime_type,data]=picture(p);
                return {type:"image",data,mime_type};
            });
            if(content.length)out.push({type:m.role==="assistant"?"model_output":"user_input",content});
            for(const {id,function:f} of m.tool_calls||[])out.push({type:"function_call",id,name:f.name,arguments:parsed(f.arguments)});
        }
        return out;
    },
    raw:r=>r.steps,
    answer(r){
        if(!["completed","requires_action","incomplete"].includes(r.status))
            throw Error(r.errors?.[0]?.message||r.error?.message||"Interaction "+r.status);
        const steps=r.steps||[],u=r.usage??{};
        return {text:steps.filter(s=>s.type==="model_output").flatMap(s=>s.content||[]).map(p=>p.text??"").join(""),cut:r.status==="incomplete",
            calls:steps.filter(s=>s.type==="function_call").map(s=>[s.id,s.name,s.arguments]),
            input:u.total_input_tokens??0,output:(u.total_output_tokens??0)+(u.total_thought_tokens??0)};
    },
    async send(cfg,state,news,timeout){
        const {system,tools,quiet,store}=state,thinking_level=cfg.effort==="none"?"low":cfg.effort;
        const options={model:cfg.model,store,...(system?{system_instruction:system}:{}),
            ...(thinking_level?{generation_config:{thinking_level}}:{}),
            ...(tools&&!quiet?{tools:tools.map(t=>({type:"function",...t.function}))}:{})};
        const revision={"Api-Revision":"2026-05-20"};
        if(store&&state.last)try{
            return {r:await post(cfg,JSON.stringify({...options,previous_interaction_id:state.last,input:news}),timeout,revision),delta:true,keeps:true};
        }catch(e){
            if(e.status!==400&&e.status!==404)throw e;
        }
        return {r:await post(cfg,JSON.stringify({...options,input:state.all(news)}),timeout,revision),keeps:store};
    }
};

// Both want their own answers back unchanged (thinking is signed), and no edits of what was sent before.
async function keeping(api,cfg,messages,tools,timeout,session){
    const old=session?null:kept.get(messages),system=messages[0]?.role==="system"?messages[0].content:"";
    const from=old?old.sent+1:system?1:0;
    const news=api.wire(session?[{role:"user",content:session.message}]:messages.slice(from),old?.names);
    const state={system,tools:tools??old?.tools,quiet:!tools&&!!old?.tools,last:session?session.last:old?.last,
        store:!cfg.stateless&&old?.store!==false&&!!(session||tools||old),
        all:session?()=>api.wire(spoken()):news=>[...(old?.wire??[]),...news]};
    const {r,delta=false,keeps=false}=await api.send(cfg,state,news,timeout);
    const {text,cut,calls,input,output}=api.answer(r),last=keeps&&!cut&&typeof r.id==="string"&&r.id.length<256?r.id:"";
    if(!session&&(tools||old)){
        if(!cut)kept.set(messages,{sent:messages.length,wire:[...(old?.wire??[]),...news,...api.raw(r)],last,store:state.store,tools:state.tools,
            names:{...old?.names,...Object.fromEntries(calls.map(([id,name])=>[id,name]))}});
        // An answer that was cut off is thrown away by the callers, and a thread cannot be continued twice.
        else if(old)old.last="";
    }
    return {choices:[{message:{role:"assistant",content:text,...(calls.length&&!cut?{tool_calls:calls.map(([id,name,args])=>
        ({id,type:"function",function:{name,arguments:JSON.stringify(args??{})}}))}:{})},finish_reason:cut?"length":calls.length?"tool_calls":"stop"}],
        usage:{prompt_tokens:input,completion_tokens:output,total_tokens:input+output},delta,last};
}

async function completions(cfg,messages,tools,timeout,session){
    const at=host(cfg),effort=cfg.effort&&(at==="openrouter.ai"?{reasoning:{effort:cfg.effort}}:{reasoning_effort:cfg.effort});
    const few={model:cfg.model,...effort};
    // For servers at home, which know these; others may refuse them.
    const many={...few,temperature:0,max_tokens:2048,...(!cfg.effort||cfg.effort==="none"?{chat_template_kwargs:{enable_thinking:false}}:{})};
    const send=options=>post(cfg,session?conversation(options,messages[0],"messages"):JSON.stringify({...options,messages,tools}),timeout);
    if(HOSTED.includes(at)||bare.has(cfg))return send(few);
    try{return await send(many)}catch(e){
        if(e.status!==400&&e.status!==422)throw e;
        session?.again();
        const result=await send(few);
        bare.add(cfg);
        return result;
    }
}

// session: true streams the chat of the kernel; {last,message,again} has the response it ended with, the new question,
// and how to stream it once more. Without tools and session the messages are a question of its own: it is not stored.
export async function infer(cfg,messages,tools,timeout=180000,session=null){
    const result=await request(cfg,messages,tools,timeout,session);
    const u=result.usage;
    const total=u?.total_tokens||(u?.prompt_tokens+u?.completion_tokens);
    const count=Number.isSafeInteger(total)&&total>0?total:0;
    const input=u?.prompt_tokens,output=u?.completion_tokens;
    const split=count>0&&Number.isSafeInteger(input)&&Number.isSafeInteger(output)&&
        input>=0&&output>=0&&input+output===count;
    globalThis.zclawUsage?.(count,split?input:-1,split?output:-1);
    if(count&&!u.total_tokens)u.total_tokens=count;
    return result;
}
async function request(cfg,messages,tools,timeout,session){
    const kind=/^https?:\/\/[^?#]+\/(chat\/completions|responses|messages|interactions)$/.exec(cfg.url)?.[1];
    if(!kind||!cfg.model)throw Error("Invalid inference endpoint");
    if(kind==="chat/completions")return completions(cfg,messages,tools,timeout,session);
    if(kind==="messages")return keeping(anthropic,cfg,messages,tools,timeout,session);
    if(kind==="interactions")return keeping(gemini,cfg,messages,tools,timeout,session);
    const before=session?null:kept.get(messages),store=!cfg.stateless&&!!(session||tools||before)&&before?.store!==false;
    // Thinking counts too, so the limit is high.
    const options={model:cfg.model,max_output_tokens:25000,store,
        ...(cfg.effort?{reasoning:{effort:cfg.effort}}:{}),
        // The server forgets the tools, unlike the messages.
        ...(tools?{tools:tools.map(t=>({type:"function",strict:false,...t.function}))}:{})};
    const whole=()=>session?conversation(options,messages[0],"input"):JSON.stringify({...options,input:items(messages)});
    const last=store&&(session?session.last:before?.last);
    let r,delta=false;
    if(last){
        // The answer that follows the sent messages is the server's own.
        const news=session?[{role:"user",content:session.message}]:messages.slice(before.sent+1);
        try{
            r=await post(cfg,JSON.stringify({...options,previous_response_id:last,input:items(news)}),timeout);
            delta=true;
        }catch(e){
            // Expired, or a server without a memory: send everything.
            if(e.status!==400&&e.status!==404)throw e;
        }
    }
    if(!r)try{r=await post(cfg,whole(),timeout)}catch(e){
        // OpenRouter refuses "store" instead of ignoring it.
        if(!store||e.status!==400)throw e;
        options.store=false;
        session?.again();
        r=await post(cfg,whole(),timeout);
    }
    const result=answer(r),remembers=options.store&&r.store!==false&&typeof r.id==="string"&&r.id.length<256;
    result.delta=delta;
    result.last=remembers&&r.status==="completed"?r.id:"";
    // An answer that was cut off is thrown away by the callers: go on from the one before it.
    if(!session&&store&&r.status==="completed")
        kept.set(messages,remembers&&!(last&&!delta)?{last:r.id,sent:messages.length}:{store:false});
    return result;
}
