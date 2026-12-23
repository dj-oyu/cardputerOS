import {existsSync,readFileSync} from "node:fs";
import {validate} from "./shared/expression.js";

const question=process.argv[2],config="/sd/zclaw/config.json";
const timeout=Number(process.argv[3]??30);
let status="設定エラー",provider="",model="",face;
async function chat(){
    let message=question;
    if(question==="/git" || question.startsWith("/git ")){
        status="端末内";
        const state=soraGitStatus();
        if(!state)return "先に作業用のファイルを開いてね。";
        if(question==="/git" || !timeout || !existsSync(config))return state;
        message="czgitで選択中のファイルの状態は「"+state+"」。"+question.slice(5);
    }
    if(!timeout || !existsSync(config)){
        status="デモ";
        await new Promise(resolve=>setTimeout(resolve,1200));
        return /こんにちは|hello|^hi/i.test(question)?"こんにちは！何を作ろう？":
            "「"+question.slice(0,48)+"」だね！";
    }
    const {url,secret,agent}=JSON.parse(readFileSync(config,"utf8"));
    if(!/^https?:\/\/[^?#]+\/webhook$/.test(url)||secret&&!url.startsWith("https://")||typeof agent!=="string")
        throw Error("Invalid gateway");
    const headers={"Content-Type":"application/json"};
    status="接続失敗";
    if(secret)headers["X-Webhook-Secret"]=secret;
    const response=await fetch(url+"?agent="+encodeURIComponent(agent),{
        method:"POST",headers,body:JSON.stringify({message}),
        redirect:"error",signal:AbortSignal.timeout(timeout*1000)
    });
    status="HTTP "+response.status;
    if(!response.ok)throw Error("Webhook error");
    status="応答エラー";
    const data=await response.json();
    provider=data.provider||"Webhook";
    model=data.model||"";
    if(data.error){
        status=data.error===429?"利用制限":"APIエラー";
        throw Error("Gateway error");
    }
    if(typeof data.response!=="string"||!data.response.trim())throw Error("Empty reply");
    if(data.expression){
        try{validate(data.expression);face=data.expression}catch{}
    }
    status="成功";
    return data.response.slice(0,300);
}
try{
    const answer=await chat();
    if(face)soraExchange(answer,status,provider,model,face.key,face.seconds??5);
    else soraExchange(answer,status,provider,model);
}catch(e){
    if(e.name==="TimeoutError")status="時間切れ";
    soraExchange(status==="利用制限"?"混み合っています。少し待ってね。":status+"。設定を確認してね。",status,provider,model,"worry",4);
}
