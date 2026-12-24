// Run "bun examples/zclaw/launcher-mock/build.mjs" from the OS root.
import {readFileSync,mkdirSync,writeFileSync} from "node:fs";
import {join} from "node:path";
const here=import.meta.dir;
const layers={};
for(const name of ["skin","eye","jacket","smile","goggles","temple","back","bangs","lock",
    ..."Face Wink Sleep Focus Laugh Leg Coat Sleeve Hand Bent Sit Laptop Dock".split(" ").map(s=>"mini"+s)])
    layers[name+".spr"]=readFileSync(join(here,"../avatar/layers",name+".spr")).toString("base64");
const bake=process.argv.includes("--bake");
const result=await Bun.build({
    entrypoints:[join(here,bake?"bake.js":"main.js")],target:"browser",minify:true,
    plugins:[{name:"embedded-layers",setup(b){
        b.onResolve({filter:/^node:fs$/},()=>({path:"fs",namespace:"virtual"}));
        b.onLoad({filter:/.*/,namespace:"virtual"},()=>({loader:"js",contents:`
            const layers=${JSON.stringify(layers)};
            export const existsSync=path=>!!layers[path];
            export const readFileSync=path=>Uint8Array.from(atob(layers[path]),ch=>ch.charCodeAt(0));
        `}));
    }}]
});
if(!result.success)throw new AggregateError(result.logs);
const js=await result.outputs[0].text();
mkdirSync("build/launcher-mock",{recursive:true});
if(bake){
    const html=join(process.cwd(),"build/launcher-mock/bake.html");
    writeFileSync(html,"<!doctype html><body><script>"+js.replaceAll("</script","<\\/script")+"</script></body>");
    const {pathToFileURL}=await import("node:url");
    const result=Bun.spawnSync([process.env.CHROME||"chromium","--headless","--disable-gpu","--disable-background-networking",
        "--user-data-dir="+join(process.cwd(),"build/launcher-mock/bake-profile"),"--dump-dom",pathToFileURL(html).href]);
    const bytes=Buffer.from(result.stdout.toString().match(/<body>([A-Za-z0-9+/=]+)<\/body>/)?.[1]||"","base64");
    if(bytes.length!==2*(4*188*130+8*88*78))throw Error("Cannot render Sora atlas. Set CHROME to a Chromium executable.");
    writeFileSync(join(here,"../home.bin"),bytes);
}else writeFileSync("build/launcher-mock/index.html",readFileSync(join(here,"template.html"),"utf8")
    .replace("/*BUNDLE*/",()=>js.replaceAll("</script","<\\/script")));
