// node examples/zclaw/avatar/studies/preview.mjs build/avatars/cztv
// Stage two review-only entry points in the output directory. For the
// preview SD, place these copies at zclaw/chat_ui.js and zclaw/characters/avatar_denjiro.js,
// and cztv.js at zclaw/shared/cztv.js. Never replace the installed skin.
import {readFileSync,writeFileSync,mkdirSync} from "node:fs";
import {resolve,relative,isAbsolute} from "node:path";
if(!process.argv[2])throw Error("Pass a separate output folder");
const dir=resolve(process.argv[2]);
const path=relative(resolve("build"),dir);
if(!path||path.startsWith("..")||isAbsolute(path))throw Error("Use a preview folder under build/");
mkdirSync(dir,{recursive:true});
function read(path){return readFileSync(new URL(path,import.meta.url),"utf8")}
let skin=read("../characters/avatar_denjiro.js");
skin=skin.replace("compact?40:152","compact?31:152").replace("tune(localSeconds(),moving),moving?t:0","globalThis.czSpot,globalThis.czTime");
if(!skin.includes("broadcast(ctx")||!skin.includes("compact?31:152"))throw Error("Review the avatar_denjiro layout");
const app='import {configureSky} from "./shared/city.js";\n'+read("../../chat_ui.js");
const start=app.indexOf("function animate("),end=app.indexOf("function change(",start);
if(start<0||end<start)throw Error("Review the chat UI");
const review=`let viewFrame=-1;
function animate(ctx,now){
    const f=draft.length;
    if(f===viewFrame)return;
    viewFrame=f;
    const id=f%30+1;
    globalThis.czSpot=id;
    globalThis.czTime=.15+Math.floor(f/30)*.44;
    configureSky({daylight:id<5?"morning":id<11?"day":id<14?"evening":id<=18?"night":"day"});
    caption=["何を作ろう？"];
    portrait(avatar,ctx,1.6,0);
    overlay(ctx);
}
`;
writeFileSync(resolve(dir,"chat_ui.js"),app.slice(0,start)+review+app.slice(end));
writeFileSync(resolve(dir,"avatar_denjiro.js"),skin);
writeFileSync(resolve(dir,"cztv.js"),read("../shared/cztv.js")+read("./cztv.js"));
