/** Offline adapter: run the real JS decoder and ShapoGFX bridge for host review. */
import {readFileSync} from 'node:fs';
import {execFileSync} from 'node:child_process';
const source=readFileSync(new URL('../../../examples/zclaw/avatar/shared/avatar_rabbit-motion.js',import.meta.url),'utf8')+readFileSync(new URL('player.js',import.meta.url),'utf8');
const {createAvatarRabbitRig}=await import('data:text/javascript;base64,'+Buffer.from('const paths=[];\n'+source).toString('base64'));
const clip=createAvatarRabbitRig(readFileSync(0));
const keys=[];
let header;
const capture={poseRig(buffer){
    const r=new Float32Array(buffer),parents=[],key=[];
    for(let i=0;i<r.length;i+=12){
        parents.push(r[i]);
        key.push(r[i+1],r[i+2],r[i+3]);
    }
    header=[parents.length,...parents].join(' ');
    keys.push(key.join(' '));
}};
for(let i=0;i<clip.frames;i++)clip.pose(capture,i/clip.fps);
const input=[header,...keys,''].join('\n');
const matrices=execFileSync('./dual',{input,encoding:'utf8'}).trim().split('\n');
for(let i=0;i<clip.frames;i++){
    const m=matrices[i].trim().split(/\s+/).map(Number);
    if(m.length!==48||!m.every(Number.isFinite))throw Error("Invalid body matrices");
    clip.pose({poseRig(buffer){
        const r=new Float32Array(buffer);
        for(let j=0;j<12;j++)r.set(m.slice(j*4,j*4+4),j*12+7);
    }},i/clip.fps);
    const h=clip.headParts();
    console.log(...m,h.glassesX,h.glassesY,h.leftU,h.leftV,h.rightU,h.rightV);
}
