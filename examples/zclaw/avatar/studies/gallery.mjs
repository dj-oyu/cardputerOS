// node examples/zclaw/avatar/studies/gallery.mjs build/avatars/cztv
// Input: QEMU screenshots spot000..089.png in three passes, each in ID order.
import {lineup} from "./guide.mjs";
import {execFileSync} from "node:child_process";
import {writeFileSync,readFileSync} from "node:fs";
import {resolve} from "node:path";
const cwd=resolve(process.argv[2]||"build/avatars/cztv");
function run(...args){return execFileSync("ffmpeg",["-v","error","-y",...args],{cwd,maxBuffer:8e6})}
const number=n=>String(n).padStart(2,"0");
const frame=i=>"spot"+String(i).padStart(3,"0")+".png";
const cards=lineup.map(([slot,name,detail],i)=>{
    const data=run("-i",frame(i),"-i",frame(i+30),"-i",frame(i+60),"-filter_complex",
        "[0:v][1:v][2:v]vstack=inputs=3,crop=608:960:16:0,split=3[a][b][c];[a]crop=608:166:0:62[x];[b]crop=608:166:0:382[y];[c]crop=608:166:0:702[z];[x][y][z]vstack=inputs=3",
        "-frames:v","1","-f","image2pipe","-c:v","png","-");
    const id=number(i+1);
    return `<article data-id="${id}" data-type="${i<18?'show':'ad'}">
        <label><input type="checkbox"><b>${id}</b> ${name}<small>${slot}</small></label>
        <div class="frame"><img alt="${name}" src="data:image/png;base64,${data.toString('base64')}"></div>
        <footer>${detail}<button class="play">番組だけ見る</button></footer></article>`;
});
const source=readFileSync(new URL("../shared/cztv.js",import.meta.url),"utf8").replaceAll("export function","function")
    +readFileSync(new URL("./cztv.js",import.meta.url),"utf8");
writeFileSync(resolve(cwd,"CZTV.html"),readFileSync(new URL("./gallery.html",import.meta.url),"utf8")
    .replace("<!--cards-->",()=>cards.join("\n")).replace("/*source*/",()=>source));
for(const [start,n,title] of [[0,10,"01-10"],[10,8,"11-18"],[18,12,"19-30"]]){
    let vf="crop=608:166:16:62,pad=608:212:0:46:0x101826,tile=2x"+n/2+":padding=8:color=0x060e18";
    for(let j=0;j<n;j++){
        const [slot,name]=lineup[j+start],x=j%2*616,y=(j>>1)*220;
        function label(tx,str,color){
            vf+=",drawtext=fontfile='C\\:/Windows/Fonts/meiryob.ttc':fontsize=22:fontcolor=0x"+color+":x="+(x+tx)+":y="+(y+10)+":text='"+str+"'";
        }
        label(14,number(j+start+1),"ffae6c");
        label(70,name,"fff2dc");
        label(481,slot.replace(":","時")+(slot==="CM"?"":"分"),"87dbd5");
    }
    run("-start_number",String(start),"-i","spot%03d.png","-vf",vf,"-frames:v","1",title+".png");
}
