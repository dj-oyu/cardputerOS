// node tests/integration/zclaw_inference.mjs: examples/zclaw/inference.mjs against a server that keeps
// responses, one that says it does not, one that has forgotten them, and the chat protocol.
import assert from "node:assert/strict";
import {createServer} from "node:http";
import {auth,infer} from "../../examples/zclaw/inference.mjs";

let measured;
globalThis.zclawUsage=(...counts)=>{measured=counts};
let mode="keep",seen=[],store=new Map(),n=0,next;
const server=createServer((req,res)=>{
    let text="";
    req.on("data",c=>text+=c);
    req.on("end",()=>{
        const body=JSON.parse(text);
        seen.push({path:req.url,headers:req.headers,body});
        const send=(code,data)=>{res.statusCode=code;res.end(JSON.stringify(data))};
        if(req.url.endsWith("/chat/completions"))return send(200,{choices:[{message:{content:"chat"},finish_reason:"stop"}]});
        const last=body.previous_response_id;
        if(last&&!store.has(last))return send(404,{error:{message:"Previous response not found"}});
        if(mode==="down")return send(500,{error:{message:"broken"}});
        const id="resp_"+ ++n,all=[...(last?store.get(last):[]),...body.input],r=next??{output:[{type:"message",content:[{type:"output_text",text:"answer "+n}]}]};
        next=null;
        if(mode==="keep"&&body.store)store.set(id,[...all,...(r.output||[])]);
        send(200,{id,store:mode!=="none"&&body.store,status:"completed",usage:{input_tokens:5,output_tokens:2,total_tokens:7},...r});
    });
}).listen(0,"127.0.0.1");
await new Promise(r=>server.once("listening",r));
const base="http://127.0.0.1:"+server.address().port+"/v1/",cfg={url:base+"responses",model:"m"};
const tools=[{type:"function",function:{name:"look",description:"d",parameters:{type:"object",properties:{}}}}];
const call={id:"fc_1",type:"function_call",call_id:"call_1",name:"look",arguments:"{\"a\":1}"};

// A conversation with a tool, a picture and an answer that is cut off.
let messages=[{role:"system",content:"s"},{role:"user",content:"q"}];
next={output:[{type:"reasoning",summary:[]},call]};
let r=await infer({...cfg,effort:"low"},messages,tools);
assert.deepEqual(r.choices[0],{message:{role:"assistant",content:"",tool_calls:[{id:"call_1",type:"function",function:{name:"look",arguments:"{\"a\":1}"}}]},finish_reason:"tool_calls"});
assert.equal(r.usage.total_tokens,7);
assert.deepEqual(measured,[7,5,2]);
assert.deepEqual(seen[0].body,{model:"m",max_output_tokens:25000,store:true,reasoning:{effort:"low"},
    tools:[{type:"function",strict:false,name:"look",description:"d",parameters:{type:"object",properties:{}}}],
    input:[{role:"system",content:"s"},{role:"user",content:"q"}]});
messages.push({role:"assistant",content:"",tool_calls:r.choices[0].message.tool_calls},{role:"tool",tool_call_id:"call_1",content:"seen"},
    {role:"user",content:[{type:"text",text:"t"},{type:"image_url",image_url:{url:"data:image/png;base64,AA"}}]});
next={status:"incomplete",incomplete_details:{reason:"max_output_tokens"},output:[]};
r=await infer(cfg,messages,tools);
assert.equal(r.choices[0].finish_reason,"length");
assert.equal(seen[1].body.previous_response_id,"resp_1");
const news=[{type:"function_call_output",call_id:"call_1",output:"seen"},
    {role:"user",content:[{type:"input_text",text:"t"},{type:"input_image",image_url:"data:image/png;base64,AA"}]}];
assert.deepEqual(seen[1].body.input,news);
messages.push({role:"user",content:"shorter"});
r=await infer(cfg,messages,undefined);
assert.equal(seen[2].body.previous_response_id,"resp_1","the cut answer is not part of the conversation");
assert.deepEqual(seen[2].body.input,[...news,{role:"user",content:"shorter"}]);
assert.ok(!seen[2].body.tools&&seen[2].body.store&&r.delta);

// The server forgets: everything goes out once more, then without a memory.
store.clear();
messages.push({role:"assistant",content:"answer 3"},{role:"user",content:"again"});
r=await infer(cfg,messages,tools);
assert.equal(seen.length,5);
assert.ok(!r.delta&&!seen[4].body.previous_response_id);
assert.deepEqual(seen[4].body.input.map(i=>i.type||i.role),["system","user","function_call","function_call_output","user","user","assistant","user"]);
messages.push({role:"assistant",content:"x"},{role:"user",content:"more"});
await infer(cfg,messages,tools);
assert.equal(seen.length,6);
assert.equal(seen[5].body.store,false);

// "store": false in the answer (Sync Strata): never ask for a stored response.
mode="none";seen=[];messages=[{role:"user",content:"q"}];
await infer(cfg,messages,tools);
messages.push({role:"assistant",content:"a"},{role:"user",content:"q2"});
r=await infer(cfg,messages,tools);
assert.equal(seen.length,2);
assert.ok(!seen[1].body.previous_response_id&&seen[1].body.input.length===3&&!r.last);

// The chat of the kernel: streamed the first time, then the new question only; all of it when forgotten.
mode="keep";seen=[];
const chunks=(...c)=>{globalThis.zclawSession=()=>c.shift()||""};
chunks(',{"role":"user","content":"one"}');
r=await infer(cfg,[{role:"system",content:"p"}],undefined,5000,{last:"",message:"one",again(){}});
assert.deepEqual(seen[0].body.input,[{role:"system",content:"p"},{role:"user",content:"one"}]);
r=await infer(cfg,[{role:"system",content:"p"}],undefined,5000,{last:r.last,message:"two",again(){}});
assert.deepEqual(seen[1].body.input,[{role:"user",content:"two"}]);
store.clear();
chunks(',{"role":"user","content":"one"},{"role":"assistant","content":"a"}',',{"role":"user","content":"two"}');
r=await infer(cfg,[{role:"system",content:"p"}],undefined,5000,{last:r.last,message:"two",again(){}});
assert.equal(seen.at(-1).body.input.length,4);
assert.ok(r.last);

// A question of its own is not stored; other errors are not tried twice; keys.
seen=[];
await infer(cfg,[{role:"user",content:"q"}]);
assert.equal(seen[0].body.store,false);
mode="down";seen=[];
await assert.rejects(infer(cfg,[{role:"user",content:"q"}]),/^Error: HTTP 500 broken$/);
assert.equal(seen.length,1);
mode="keep";
next={status:"failed",error:{message:"no luck"}};
await assert.rejects(infer(cfg,[{role:"user",content:"q"}]),/no luck/);
assert.throws(()=>auth({url:"http://x/v1/responses",key:"k"}),/Use HTTPS/);
seen=[];
await infer({url:base+"chat/completions",model:"m",key:"k",privateTest:true},[{role:"user",content:"q"}],tools);
assert.equal(seen[0].headers["x-api-key"],"k");
assert.equal(seen[0].headers.authorization,"Bearer k");
assert.deepEqual(seen[0].body.tools,tools);
server.close();

// Anthropic, Gemini and the hosted chat servers, by their addresses.
const calls=[];
let replies=[];
globalThis.fetch=async(url,{headers,body})=>{
    calls.push({url,headers,body:JSON.parse(body)});
    const [status,data]=replies.shift();
    return {ok:status<400,status,json:async()=>data};
};
const ask=async(cfg,m,t,reply,session)=>{replies=reply;calls.length=0;return infer({model:"m",key:"k",...cfg},m,t,1000,session)};
const picture={role:"user",content:[{type:"text",text:"look"},{type:"image_url",image_url:{url:"data:image/png;base64,AA=="}}]};
const say=text=>({role:"user",content:text});

// Anthropic: thinking comes back unchanged, a picture that was replaced in the list stays as it was sent.
cfg.url="https://api.anthropic.com/v1/messages";
const think={type:"thinking",thinking:"",signature:"sig"};
const use=id=>[200,{id:"msg_"+id,stop_reason:"tool_use",content:[think,{type:"tool_use",id:"tu_"+id,name:"look",input:{a:1}}],usage:{input_tokens:1,cache_read_input_tokens:2,output_tokens:3}}];
const words=(id,text)=>[200,{id:"msg_"+id,stop_reason:"end_turn",content:[{type:"text",text}],usage:{}}];
messages=[{role:"system",content:"s"},say("q")];
r=await ask({...cfg,effort:"none"},messages,tools,[use(1)]);
assert.deepEqual(r.choices[0].message.tool_calls,[{id:"tu_1",type:"function",function:{name:"look",arguments:"{\"a\":1}"}}]);
assert.equal(r.usage.total_tokens,6);
assert.deepEqual(measured,[6,3,3]);
assert.equal(calls[0].headers["x-api-key"],"k");
assert.ok(!calls[0].headers.Authorization&&calls[0].headers["anthropic-beta"]&&calls[0].headers["anthropic-version"]);
assert.deepEqual(calls[0].body,{model:"m",max_tokens:16000,cache_control:{type:"ephemeral"},output_config:{effort:"low"},system:"s",
    tools:[{name:"look",description:"d",input_schema:{type:"object",properties:{}}}],messages:[{role:"user",content:[{type:"text",text:"q"}]}],thread:{type:"create"}});
messages.push({role:"assistant",content:"",tool_calls:r.choices[0].message.tool_calls},{role:"tool",tool_call_id:"tu_1",content:"seen"},{...picture});
r=await ask(cfg,messages,tools,[use(2)]);
const results=[{type:"tool_result",tool_use_id:"tu_1",content:"seen"},{type:"text",text:"look"},{type:"image",source:{type:"base64",media_type:"image/png",data:"AA=="}}];
assert.deepEqual(calls[0].body,{model:"m",max_tokens:16000,cache_control:{type:"ephemeral"},messages:[{role:"user",content:results}],thread:{type:"continue",previous_message_id:"msg_1"}});
messages[4].content="(old)";
messages.push({role:"assistant",content:"",tool_calls:r.choices[0].message.tool_calls},{role:"tool",tool_call_id:"tu_2",content:""});
r=await ask(cfg,messages,tools,[[404,{error:{message:"gone",details:{error_code:"thread_not_found"}}}],[200,{...use(3)[1],stop_reason:"max_tokens"}]]);
assert.equal(r.choices[0].finish_reason,"length");
const all=[{role:"user",content:[{type:"text",text:"q"}]},{role:"assistant",content:use(1)[1].content},{role:"user",content:results},
    {role:"assistant",content:use(2)[1].content},{role:"user",content:[{type:"tool_result",tool_use_id:"tu_2",content:"(empty)"}]}];
assert.deepEqual(calls[1].body.messages,all);
messages.push(say("shorter"));
r=await ask(cfg,messages,undefined,[words(4,"done")]);
assert.equal(r.choices[0].message.content,"done");
assert.deepEqual(calls[0].body.tool_choice,{type:"none"});
assert.ok(calls[0].body.tools&&!calls[0].body.thread&&!calls[0].headers["anthropic-beta"]);
assert.deepEqual(calls[0].body.messages.at(-1).content.at(-1),{type:"text",text:"shorter"});
await assert.rejects(ask(cfg,messages,tools,[[404,{error:{message:"no such model"}}]]),/no such model/);
// A server that knows no threads, a refusal, and no memory wanted.
messages=[say("q")];
r=await ask(cfg,messages,tools,[[400,{}],words(1,"a")]);
assert.ok(!calls[1].body.thread&&!r.last);
await ask({...cfg,stateless:true},[say("q")],tools,[words(1,"a")]);
assert.ok(!calls[0].body.thread);
await ask({url:"https://example.org/v1/messages"},[say("q")],tools,[words(1,"a")]);
assert.ok(!calls[0].body.thread&&calls[0].headers.Authorization);
await assert.rejects(ask(cfg,[say("q")],undefined,[[200,{stop_reason:"refusal",content:[]}]]),/断りました/);

// The chat of the kernel, forgotten by the server.
chunks(',{"role":"user","content":"one"},{"role":"assistant","content":"a"}',',{"role":"user","content":"two"}');
r=await ask(cfg,[{role:"system",content:"p"}],undefined,[[404,{error:{details:{error_code:"thread_not_found"}}}],words(9,"b")],{last:"msg_8",message:"two"});
assert.deepEqual(calls.map(c=>c.body.messages.map(m=>m.content[0].text).join()),["two","one,a,two"]);
assert.equal(calls[1].body.system,"p");
assert.equal(r.last,"msg_9");

// Gemini.
cfg.url="https://generativelanguage.googleapis.com/v1beta/interactions";
const steps=[{type:"thought",signature:"x"},{type:"function_call",id:"c1",name:"look",arguments:{a:1}}];
messages=[{role:"system",content:"s"},say("q")];
r=await ask({...cfg,effort:"high"},messages,tools,[[200,{id:"i1",status:"requires_action",steps,usage:{total_input_tokens:1,total_output_tokens:2,total_thought_tokens:3}}]]);
assert.equal(r.usage.total_tokens,6);
assert.deepEqual(calls[0].body,{model:"m",store:true,system_instruction:"s",generation_config:{thinking_level:"high"},tools:[{type:"function",...tools[0].function}],
    input:[{type:"user_input",content:[{type:"text",text:"q"}]}]});
assert.ok(calls[0].headers["x-goog-api-key"]==="k"&&!calls[0].headers.Authorization);
messages.push({role:"assistant",content:"",tool_calls:r.choices[0].message.tool_calls},{role:"tool",tool_call_id:"c1",content:"seen"},picture);
const done=[200,{id:"i2",status:"completed",steps:[{type:"model_output",content:[{type:"text",text:"ok"}]}]}];
r=await ask(cfg,messages,tools,[[404,{}],done]);
const more=[{type:"function_result",call_id:"c1",name:"look",result:[{type:"text",text:"seen"}]},
    {type:"user_input",content:[{type:"text",text:"look"},{type:"image",data:"AA==",mime_type:"image/png"}]}];
assert.equal(calls[0].body.previous_interaction_id,"i1");
assert.deepEqual(calls[0].body.input,more);
assert.deepEqual(calls[1].body.input,[{type:"user_input",content:[{type:"text",text:"q"}]},...steps,...more]);
assert.equal(r.choices[0].message.content,"ok");
await ask(cfg,[say("q")],undefined,[done]);
assert.equal(calls[0].body.store,false);

await assert.rejects(ask(cfg,[say("q")],undefined,[[400,[{error:{message:"API key not valid."}}]]]),/API key not valid/);

// Hosted chat servers get only what they know; others are asked again without the extras.
await ask({url:"https://openrouter.ai/api/v1/chat/completions",effort:"low"},[say("q")],undefined,[[200,{choices:[]}]]);
assert.deepEqual(calls[0].body,{model:"m",reasoning:{effort:"low"},messages:[say("q")]});
assert.ok(calls[0].headers.Authorization&&!calls[0].headers["x-api-key"]);
await ask({url:"https://example.org/v1/chat/completions"},[say("q")],undefined,[[400,{}],[200,{choices:[]}]]);
assert.ok(calls[0].body.chat_template_kwargs&&!calls[1].body.chat_template_kwargs&&!("temperature" in calls[1].body));
// OpenRouter's Responses API refuses "store".
r=await ask({url:"https://openrouter.ai/api/v1/responses"},[say("q")],tools,[[400,{}],[200,{id:"r",status:"completed",output:[]}]]);
assert.ok(calls[1].body.store===false&&!r.last);
console.log("zclaw_inference: Responses, Anthropic threads, Gemini interactions and Chat Completions");
