// Local stdio MCP adapter. The panel owns the QEMU token.
import {createInterface} from "node:readline";
import {tool,validate} from "./shared/expression.js";

async function dispatch(method,params){
    switch(method){
    case "initialize":return {
        protocolVersion:["2024-11-05","2025-03-26","2025-06-18","2025-11-25"].includes(params.protocolVersion)
            ?params.protocolVersion:"2025-06-18",
        instructions:"ソラの表情専用。選択中のB1にのみ反映。会話の返答は別途ユーザーに返してください。",
        capabilities:{tools:{}},serverInfo:{name:"companion",version:"1.0.0"}
    };
    case "ping":return {};
    case "tools/list":return {tools:[tool]};
    case "tools/call":{
        if(params.name!==tool.name)throw {code:-32602,message:"Unknown tool"};
        try{
            validate(params.arguments);
            const origin="http://127.0.0.1:18118";
            const res=await fetch(origin+"/chat",{
                method:"POST",headers:{"Content-Type":"application/json","X-Panel":"1",Origin:origin},
                body:JSON.stringify({expression:params.arguments}),signal:AbortSignal.timeout(3000),redirect:"error"
            });
            if(!res.ok)throw Error("Companion unavailable or Sora (B1) not selected");
            const data=await res.json();
            if(data.scene!=="B1"||data.expression!==params.arguments.key)throw Error("Sora (B1) did not confirm expression");
            return {content:[{type:"text",text:data.expression}]};
        }catch(e){
            return {isError:true,content:[{type:"text",text:e.message}]};
        }
    }
    default:throw {code:-32601,message:"Unknown method"};
    }
}
for await(const line of createInterface({input:process.stdin})){
    let id=null;
    try{
        const request=JSON.parse(line);
        if(request?.jsonrpc!=="2.0"||typeof request.method!=="string")throw {code:-32600,message:"Invalid request"};
        if(request.id===undefined)continue;
        id=request.id;
        const result=await dispatch(request.method,request.params??{});
        console.log(JSON.stringify({jsonrpc:"2.0",id,result}));
    }catch(e){
        console.log(JSON.stringify({jsonrpc:"2.0",id,error:{code:e.code??-32700,message:e.message}}));
    }
}
