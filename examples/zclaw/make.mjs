import {readFileSync, writeFileSync, existsSync} from "node:fs";

const [tree, name, ...words] = process.argv.slice(2);
const jsx=words[0]==="--jsx";
const hono=words[0]==="--hono";
if(jsx||hono)words.shift();
const goal = words.join(" ");
const valid = s => typeof s === "string" && /^[A-Za-z][A-Za-z0-9_-]{0,15}$/.test(s);
if (!valid(tree) || !valid(name) || !goal || goal.length > 512)
    throw Error("node /sd/zclaw/make.mjs TREE NAME prompt... | --demo | --studio | --motion");
const path = "/wt/" + tree + "/" + name + (jsx?".jsx":".js");
if (existsSync(path)) throw Error("Choose a new name. Open existing source in zcode.");
if (typeof globalThis.oxideStep !== "function") throw Error("Build with CZ_ZCLAW");

// Compile data to calls on the same UI factory as TSX. Never interpolate
// model-provided identifiers, expressions, event handlers or method names.
const fields = {
    Box:"padding gap background", Stack:"padding background", Row:"gap padding background",
    Column:"gap padding background", Grid:"columns gap", Text:"size color",
    Svg:"width height viewBox", Canvas:"width height fps",
    G:"", Rect:"x y width height", Circle:"cx cy r", Line:"x1 y1 x2 y2",
    Path:"d", Polygon:"points", SvgText:"x y size",
    Icon:"d size color", Image:"rows palette scale",
    Progress:"width height max color", Chart:"width height min max color values",
    Slider:"label min max step", Input:"placeholder maxLength", Toggle:"label",
    List:"items limit", ScrollView:"limit gap", Tabs:"labels", Modal:"title",
    Button:""
};
const shapes = ["G","Rect","Circle","Line","Path","Polygon","SvgText"];
const ops = {moveTo:2,lineTo:2,fillRect:4,strokeRect:4,arc:5,fillText:3,beginPath:0,
    fill:0,stroke:0,closePath:0,quadraticCurveTo:4,bezierCurveTo:6,translate:2,
    rotate:1,scale:2,save:0,restore:0,clipRect:4};
const literal = v => v === "$value" ? "value" : v === "$input" ? "input" : JSON.stringify(v);
function canvasCode(commands) {
    if (!Array.isArray(commands) || commands.length>64) throw Error("Canvas commands");
    return "c=>{" + commands.map(command=>{
        if (!Array.isArray(command)) throw Error("Expected Canvas array");
        const [op,...args]=command;
        if (typeof op==="string" && Object.hasOwn(ops,op) && args.length===ops[op])
            return "c."+op+"("+args.map(literal).join(",")+");";
        if (typeof op==="string" && ["fillStyle","strokeStyle","lineWidth","globalAlpha","fontSize"].includes(op)
            && args.length===1) return "c."+op+"="+literal(args[0])+";";
        throw Error("Unknown Canvas command or argument count");
    }).join("")+"}";
}

const frameOps = {clear:1,fillRect:5,fillCircle:4,drawLine:5};
function frameArg(v) {
    if (v==="$value" || Number.isFinite(v)) return literal(v);
    if (typeof v==="string" && /^#[0-9a-f]{6}$/i.test(v)) return "0x"+v.slice(1);
    if (Array.isArray(v) && v.length===5 && v[0]==="wave" && v.slice(1).every(Number.isFinite)
        && v[3]>=100 && v[3]<=60000) {
        const [,center,amplitude,period,phase]=v;
        return "("+center+"+("+amplitude+")*Math.sin(t*"+(2*Math.PI/period)+"+("+phase+")))";
    }
    throw Error("Invalid animated argument");
}
function frameCode(commands) {
    if (!Array.isArray(commands) || !commands.length || commands.length>64) throw Error("Frame commands");
    return "(c,t)=>{" + commands.map(command=>{
        if (!Array.isArray(command)) throw Error("Frame command array");
        const [op,...args]=command;
        if (typeof op!=="string" || !Object.hasOwn(frameOps,op) || args.length!==frameOps[op])
            throw Error("Invalid animated command");
        return "c."+op+"("+args.map(frameArg).join(",")+");";
    }).join("")+"}";
}

function layoutCode(view,buttons) {
    let count=0,live=false;
    function node(spec,depth,svg) {
        if (++count>48 || depth>10 || !Array.isArray(spec)) throw Error("Invalid layout size");
        const [tag,p,...children]=spec;
        if (typeof tag!=="string" || !Object.hasOwn(fields,tag) || shapes.includes(tag)!==svg ||
            !p || typeof p!=="object" || Array.isArray(p)) throw Error("Invalid layout element");
        const keys=fields[tag].split(" ").filter(Boolean);
        if (svg) keys.push("fill","stroke","opacity","strokeWidth","clip","transform");
        const props=[];
        for (const key of Object.keys(p)) {
            if (keys.includes(key)) props.push(key+":"+literal(p[key]));
            else if (!((tag==="Button" && key==="action") || (tag==="Canvas" && key==="commands")))
                throw Error("Unknown property for "+tag);
        }
        const id=count;
        const local=(prop,event,init)=>props.push(prop+":local["+id+"]??"+init,
            event+":v=>{local["+id+"]=v;redraw()}");
        switch(tag) {
        case "Button": {
            if (p.action==="open") props.push("onPress:()=>{popup=true;redraw()}");
            else {
                const b=Number.isInteger(p.action) && buttons[p.action];
                if (!b) throw Error("Unknown button action");
                props.push("onPress:()=>press("+JSON.stringify(b.code)+")");
                if (!children.length) children.push(b.label);
            }
            break;
        }
        case "Canvas":
            if (p.fps===undefined) props.push("draw:"+canvasCode(p.commands));
            else {
                if (live || ![15,30,60].includes(p.fps)) throw Error("One animated Canvas at 15/30/60 fps");
                live=true;
                props.push("onFrame:"+frameCode(p.commands));
            }
            break;
        case "Progress": props.push("value:value"); break;
        case "Slider": props.push("value:value","onChange:v=>press(String(v|0))"); break;
        case "Toggle": props.push("value:!!value","onChange:v=>press(v?'1':'0')"); break;
        case "Input": props.push("value:input","onChange:v=>{input=v;redraw()}"); break;
        case "Modal": props.push("open:popup","onClose:()=>{popup=false;redraw()}"); break;
        case "List":
            if (!Array.isArray(p.items) || p.items.some(s=>typeof s!=="string")) throw Error("List items");
            props.push("renderItem:v=>h(Text,null,v)");
            local("offset","onScroll","0"); break;
        case "ScrollView": local("offset","onScroll","0"); break;
        case "Tabs":
            if (!Array.isArray(p.labels) || children.length!==p.labels.length || !children.length)
                throw Error("Tabs must match labels");
            local("index","onChange","0"); break;
        }
        const args=children.map(c=>{
            if (["Button","Text","SvgText"].includes(tag) && ["string","number"].includes(typeof c))
                return jsx?"{"+literal(c)+"}":literal(c);
            if (!["Row","Column","Grid","Box","Stack","ScrollView","Tabs","Modal","Svg","G"].includes(tag))
                throw Error("Unexpected child for "+tag);
            return node(c,depth+1,tag==="Svg" || tag==="G");
        });
        if(jsx){
            const prefix="<"+tag+props.map(prop=>{
                const at=prop.indexOf(":");
                return " "+prop.slice(0,at)+"={"+prop.slice(at+1)+"}";
            }).join("");
            const nl="\n"+"  ".repeat(depth);
            return args.length?prefix+">"+nl+"  "+args.join(nl+"  ")+nl+"</"+tag+">":prefix+" />";
        }
        return "h("+tag+",{"+props.join(",")+"}"+(args.length?",\n"+"  ".repeat(depth+1)+args.join(",\n"+"  ".repeat(depth+1)):"")+")";
    }
    return node(view,0,false);
}

// Treat every field as data, including strings that will appear in the emitted source.
function render(spec) {
    if(hono)return renderServer(spec);
    const {title, initial, buttons} = spec;
    const int = v => Number.isInteger(v) && (v | 0) === v;
    const text = (s,n) => typeof s === "string" && /^[ -~]+$/.test(s) && s.trim() && s.length <= n;
    if (!text(title,22) || !int(initial) || !Array.isArray(buttons) || (!spec.view && !buttons.length) || buttons.length > 3)
        throw Error("Invalid title, initial or button count");
    const rows = buttons.map(({label,code,expect},i) => {
        if (!text(label,7) || !text(code,192) || !int(expect))
            throw Error("Invalid label, code or expect for button " + i);
        const actual = globalThis.oxideStep(code, initial);
        if (actual !== expect) throw Error("Button " + i + " produced " + actual + " instead of expect");
        return `            h(Button, {onPress: () => press(${JSON.stringify(code)})}, ${JSON.stringify(label)})`;
    });
    if(jsx&&spec.frames){
        if(spec.view)throw Error("Choose frames or view, not both");
        if(buttons.length&&!spec.frames.some(cmd=>Array.isArray(cmd)&&cmd.includes("$value")))
            throw Error("Use $value in a frame command so the button affects the drawing");
        spec.view=["Column",{gap:4},["Canvas",{width:248,height:66,fps:30,commands:spec.frames}],
            ["Row",{gap:4},["Text",{},title],...buttons.map((_,action)=>["Button",{action}])]];
    }
    if(jsx&&!spec.view)spec.view=["Column",{gap:4},["Text",{},title],["Text",{},"$value"],
        ["Row",{gap:4},...buttons.map((_,action)=>["Button",{action}])]];
    return `const h = UI.createElement;
let value = ${initial};
${spec.view ? 'let input = "", popup = false; /** @type {number[]} */ const local = [];' : ""}

${jsx?`const {oxideStep} = /** @type {typeof globalThis & {oxideStep:(program:string,state:number)=>number}} */ (globalThis);
/** @param {string} code */`:""}
function press(code) {
    value = oxideStep(code, value);
    ${jsx?"":'console.log("state", value);'}
    redraw();
}

export default function App() {
    return ${spec.view ? layoutCode(spec.view,buttons) : `h(Column, {gap: 8, padding: 8},
        h(Text, {size: 10, color: 0x5be8c1}, ${JSON.stringify(title)}),
        h(Text, null, value),
        h(Row, {gap: 6},
${rows.join(",\n")}
        ),
        h(Text, {color: 0xa6b9d1}, "Use arrows and Enter")
    )`};
}
`;
}

async function request(config, message) {
    const {url, agent, secret} = config;
    if (typeof url !== "string" || !/^https?:\/\/[^?#]+\/webhook$/.test(url) || !valid(agent))
        throw Error("Check webhook URL and agent");
    const headers = {"Content-Type":"application/json"};
    if (secret) {
        if (!url.startsWith("https://")) throw Error("Use HTTPS with a secret");
        headers["X-Webhook-Secret"] = secret;
    }
    const res = await fetch(url + "?agent=" + agent, {
        method:"POST", headers, body:JSON.stringify({message}),
        signal:AbortSignal.timeout(60000), redirect:"error"
    });
    if (!res.ok || !res.body) throw Error("Webhook HTTP " + res.status);
    const reader = res.body.getReader();
    const bytes = new Uint8Array(8192);
    let pos = 0;
    for (;;) {
        const {done,value} = await reader.read();
        if (done) break;
        if (pos + value.length > bytes.length) {
            await reader.cancel();
            throw Error("Webhook response too large");
        }
        bytes.set(value,pos);
        pos += value.length;
    }
    const reply = JSON.parse(new TextDecoder().decode(bytes.subarray(0,pos)));
    if (reply.error || typeof reply.response !== "string") throw Error("Webhook response missing");
    return reply.response;
}

const motionInstructions = `Build an editable JSX UI for ShapoGFX. Return exactly one JSON object, starting with { and ending with }. No markdown, wrapper or explanation.
Example of a stationary circle controlled by a button:
{"title":"Circle","initial":5,"buttons":[{"label":"Toggle","code":"x 5 == 10 5 ?","expect":10}],"frames":[["clear","#111933"],["fillCircle",124,33,"$value","#ff8800"]]}
Adapt the example to the requested direction, color and controls. To animate replace ONE coordinate with a wave array. For up/down, keep x constant and replace y. For left/right, keep y constant and replace x. Canvas is 248 by 66 pixels at 30 fps. Keep shapes inside. Each wave is ["wave",center,amplitude,period_ms,phase_radians]. Only use clear(color), fillCircle(x,y,r,color), fillRect(x,y,w,h,color), drawLine(x1,y1,x2,y2,color) as arrays as shown. Colors are #rrggbb.
The integer state starts at initial. Use "$value" in frames for the parameter controlled by buttons. Each button uses space-separated postfix code with x as current value. "condition yes no ?" selects one of two values. expect is the integer after one press from initial. Use printable ASCII title up to 22 characters, labels up to 7. No view field. User request: `;

const instructions = `Design a one-screen integer app. Return only JSON, no markdown.
Example: {"title":"Score","initial":0,"buttons":[{"label":"Add","code":"x 1 +","expect":1},{"label":"Clear","code":"0","expect":0}]}.
Use 1-3 buttons (or zero with a custom view). Title up to 22 printable ASCII characters, labels 1-7.
Each button transforms current signed int32 x. code is postfix, space-separated,
max 23 tokens. Allowed: x, signed integer literals, + - * / % < > ==,
and ternary (condition yes no ?). Each operation truncates to int32, comparisons
return 0 or 1. expect is the integer after one press from initial.
Optionally add view as [tag,props,...children] with required props object. 260x106 pixels.
Example ["Column",{"gap":3},["Text",{},"$value"],["Progress",{"max":10}],["Button",{"action":0}]].
Tags and properties: ${JSON.stringify(fields)}. Text and SvgText accept string children.
Button action is a zero-based button index or "open" for Modal. Slider, Toggle and Progress
use the integer state. Input updates "$input". Tabs has one child per label. List items are strings.
Svg children G Rect Circle Path Polygon Line SvgText support fill stroke strokeWidth opacity,
RGB #rrggbb colors. Canvas commands are arrays [method,...args] or [style,value].
Methods with argument counts: ${JSON.stringify(ops)}. Styles fillStyle strokeStyle lineWidth globalAlpha.
For one animated Canvas add fps 15, 30 or 60 and use ONLY these commands instead:
${JSON.stringify(frameOps)}. Color is the last argument. Start with clear.
Use numbers, "$value", #rrggbb, or ["wave",center,amplitude,period_ms,phase_radians] for motion.
For example ["Canvas",{"width":240,"height":50,"fps":30,"commands":[["clear","#122036"],["fillCircle",["wave",120,80,2400,0],25,8,"#65eed0"]]}].
Never emit code or Markdown. Return a single JSON object. User request: `;

// Only route data is model-controlled. Never run a model-supplied JS string.
function renderServer({path,greeting}){
    if(typeof path!=="string"||!/^\/[a-z][a-z0-9_-]{0,23}\/:name$/.test(path)||
       typeof greeting!=="string"||!greeting.trim()||greeting.length>48)
        throw Error("Expected /hello/:name and a short greeting");
    if(!existsSync("/sd/hono/dist/index.js"))throw Error("Install Hono on SD");
    return `import http from "node:http";
import {Hono} from "/sd/hono/dist/index.js";
const app=new Hono();
const greeting=${JSON.stringify(greeting)};
app.get(${JSON.stringify(path)},c=>c.json({name:c.req.param("name"),greeting}));
const host="127.0.0.1";
const test=process.argv[2]==="--test";
const server=http.createServer(async(req,res)=>{
    const reply=await app.fetch(new Request("http://"+host+req.url,{method:req.method}));
    res.writeHead(reply.status,{"Content-Type":reply.headers.get("content-type")});
    res.end(await reply.text());
});
server.listen(test?0:8787,host,()=>{
    const port=server.address().port;
    if(!test){console.log("Listening",host,port);return}
    http.get({host,port,path:${JSON.stringify(path.replace(":name","Sora"))},agent:false},res=>{
        let body="";
        res.on("data",chunk=>body+=chunk.toString());
        res.on("end",()=>{
            server.close();
            const data=JSON.parse(body);
            if(res.statusCode!==200||data.name!=="Sora"||data.greeting!==greeting)throw Error("Unexpected reply");
            console.log("hono-ok",res.statusCode,body);
        });
    });
});
`;
}
async function generate() {
    if(hono&&goal==="--demo")return renderServer(existsSync("/sd/zclaw/hono.json") ?
        JSON.parse(readFileSync("/sd/zclaw/hono.json","utf8")) : {path:"/hello/:name",greeting:"こんにちは"});
    if (goal === "--demo" || goal === "--studio" || goal === "--motion")
        return render(JSON.parse(readFileSync("/sd/zclaw/"+goal.slice(2)+".json","utf8")));
    const direct=existsSync("/sd/zclaw/inference.json");
    const config = direct?(await import("./inference.mjs")).config():JSON.parse(readFileSync("/sd/zclaw/config.json","utf8"));
    let feedback = "";
    for (let attempt = 0; attempt < 3; attempt++) {
        const task=hono?'Return only JSON {"path":"/hello/:name","greeting":"こんにちは"}. One short ASCII route segment followed by /:name. User request: ':
            jsx&&/animat|bounc|motion|アニメ|動か|跳ね|揺れ|弾[むま]|回転/i.test(goal)?motionInstructions:
            (jsx?"Build an editable JSX UI for ShapoGFX. Include view. ":"")+instructions;
        const message=task+goal+feedback;
        const reply = direct?(await (await import("./inference.mjs")).infer(config,[{role:"user",content:message}])).choices[0].message.content
                            :await request(config,message);
        try {
            return render(JSON.parse(reply));
        } catch (err) {
            if (attempt === 2) throw Error("No valid app after 3 attempts");
            feedback = "\nPrevious reply: " + reply.slice(0,1024) +
                "\nCorrect this error: " + String(err.message).slice(0,120);
        }
    }
}

const source = await generate();
writeFileSync(path, source, {flag:"wx"});
console.log("Created", path);
console.log("zcode: Ctrl+O open, F5 preview, I install, Ctrl+K review");
