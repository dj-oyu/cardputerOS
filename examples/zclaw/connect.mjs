// Settings > Inference servers. connect.mjs models|test SERVER [part of a model's name]
// "models" lists what the server has, "test" asks it one question.
// The answer is lines of text: MODEL id, MORE, OK text, or FAIL reason. The key is never printed.
import {auth,config,infer} from "./inference.mjs";
const why=e=>{
    const s=String(e?.cause?.code||e?.code||e?.message||e),http=/^HTTP (\d+)/.exec(s)?.[1];
    if(e?.name==="TimeoutError"||/ETIMEDOUT|timed? ?out/i.test(s))return "時間切れ。サーバーが動いているか、同じネットワークかを確認してください。";
    if(http==="401"||http==="403"||http==="400"&&/api key/i.test(s))return "鍵が違うか、権限がありません (HTTP "+http+")。";
    if(http==="404")return "接続先のパスかモデル名が違います (HTTP 404)。";
    if(http==="402")return "残高がありません (HTTP 402)。";
    if(http==="429")return "利用制限です。少し待ってください (HTTP 429)。";
    if(http)return "サーバーのエラー。モデル名も確認してください。 "+s.replace(/[\r\n]+/g," ").slice(0,110);
    if(/ENOTFOUND|EAI_/.test(s))return "サーバー名が見つかりません。Wi-Fi と接続先を確認してください。";
    if(/ECONNREFUSED/.test(s))return "接続を断られました。ポート番号とサーバーの起動を確認してください。";
    if(/EHOSTUNREACH|ENETUNREACH/.test(s))return "ネットワークに届きません。Wi-Fi を確認してください。";
    if(/TRUST_STORE/.test(s))return "HTTPS に使う証明書の一覧が SD にありません (/tools/node/ca.pem)。ZClaw の README を見てください。";
    if(/cert|tls|x509|ssl/i.test(s))return "HTTPS の証明書を確認できません。時計と接続先を確認してください。";
    if(/Use HTTPS/.test(s))return "鍵を HTTP で送る許可がありません。鍵を設定し直してください。";
    return s.replace(/[\r\n]+/g," ").slice(0,120);
};
try{
    const cfg=config(process.argv[3]),part=(process.argv[4]||"").toLowerCase(),MAX=40;
    if(process.argv[2]==="models"){
        const google=cfg.url.endsWith("/interactions"),router=cfg.url.startsWith("https://openrouter.ai/");
        const base=cfg.url.replace(/\/(chat\/completions|responses|messages|interactions)$/,"/models");
        // OpenRouter has hundreds: the most used first.
        const query=google?"?pageSize=1000":router?"?supported_parameters=tools&sort=most-popular"+(part?"":"&limit="+(MAX+1)):
            cfg.url.startsWith("https://api.anthropic.com/")?"?limit=1000":"";
        const response=await fetch(base+query,
            {headers:auth(cfg),redirect:"error",signal:AbortSignal.timeout(20000)});
        const body=await response.json().catch(()=>({}));
        if(!response.ok)throw Error("HTTP "+response.status+" "+(body.error?.message??""));
        let list=google?(body.models||[]).filter(m=>!m.supportedGenerationMethods||m.supportedGenerationMethods.includes("generateContent")):
            Array.isArray(body.data)?body.data:[];
        if(cfg.url.startsWith("https://api.openai.com/"))list=list.sort((a,b)=>(b.created||0)-(a.created||0))
            .filter(m=>!/embedding|whisper|tts|dall-e|image|audio|realtime|moderation|transcribe|sora|babbage|davinci/.test(m.id));
        // ":batch" of OpenRouter answers hours later.
        const names=list.map(m=>google?m?.name?.replace(/^models\//,""):m?.id)
            .filter(id=>typeof id==="string"&&/^[!-~]{1,95}$/.test(id)&&!id.endsWith(":batch")&&id.toLowerCase().includes(part));
        if(!names.length)throw Error(part?"「"+part+"」を含むモデルはありません":"モデルの一覧が空です");
        for(const id of names.slice(0,MAX))console.log("MODEL "+id);
        if(names.length>MAX||part)console.log("MORE");
    }else{
        const start=performance.now();         // Date.now() counts whole seconds here
        const stateful=!cfg.stateless&&!cfg.url.endsWith("/chat/completions");
        const messages=[{role:"user",content:"「はい」とだけ答えて。"}];
        // Tools make it a conversation, which the server may keep.
        const none=[{type:"function",function:{name:"nothing",description:"Never call this",parameters:{type:"object",properties:{}}}}];
        let result=await infer(cfg,messages,stateful?none:undefined,30000);
        const {content:text,tool_calls:calls=[]}=result.choices?.[0]?.message??{};
        if(typeof text!=="string"&&!calls.length)throw Error("返事の形式が違います");
        const seconds=((performance.now()-start)/1000).toFixed(1);
        if(stateful){
            // A model may call the tool all the same, and then wants its result.
            messages.push({role:"assistant",content:text||"",tool_calls:calls},
                ...calls.map(({id})=>({role:"tool",tool_call_id:id,content:"ok"})),{role:"user",content:"もう一度、同じ返事をして。"});
            result=await infer(cfg,messages,none,30000);
        }
        console.log("OK "+seconds+" 秒  返事: "+((text||"").trim().replace(/\s+/g," ").slice(0,40)||"（文なし）")+
            (stateful?"  差分送信: "+(result.delta?"使えます":"非対応（毎回すべて送ります）"):""));
    }
}catch(e){console.log("FAIL "+why(e))}
