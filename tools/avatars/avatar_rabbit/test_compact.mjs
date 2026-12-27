/** Compare JS input rows and drawing calls using the same world transforms.
 * test_bake.py generates both sets of clips in a temporary directory.
 */
import {readFileSync, readdirSync} from 'node:fs';
import {join} from 'node:path';
import assert from 'node:assert/strict';

const root=process.argv[2];
async function load(dir){
    const code=readFileSync(join(dir,'outfit.js'),'utf8');
    const {createAvatarRabbitRig}=await import('data:text/javascript;base64,'+Buffer.from(code).toString('base64'));
    return createAvatarRabbitRig(readFileSync(join(dir,'motion.rig')));
}
function sample(clip,time,skip){
    const calls=[];
    const record=(...args)=>calls.push(args);
    const ctx={
        poseRig(buffer,t){
            const r=new Float32Array(buffer);
            const n=clip.headParts?12:15+skip;
            assert.equal(r.length,n*12);
            record(t);
            for(let j=skip;j<n;j++){
                const i=j*12,parent=r[i];
                const local=Array.from(r.subarray(i+1,i+7));
                if(skip && (parent===1||parent===2)){
                    for(const k of [0,1,3,4])local[k]+=r[parent*12+1+k];
                }
                record(Math.max(-1,parent-skip),...local);
                // Supply identical nontrivial world transforms for drawing.
                const slot=j-skip+(clip.headParts&&j>=9?1:0);
                r.set([slot,2*slot,.8,.6],i+7);
            }
        },
        strokeQuad:record,fillTriangle:record,fillOval:record
    };
    clip.pose(ctx,time);
    clip.draw(ctx,25,-198,.5);
    for(const side of [0,1])clip.arm(ctx,25,-198,.5,side);
    return calls;
}
for(const name of readdirSync(root)){
    const full=await load(join(root,name,'full'));
    const small=await load(join(root,name,'compact'));
    const parts=await load(join(root,name,'parts'));
    assert.equal(full.frames,small.frames);
    assert.equal(full.fps,small.fps);
    for(let i=0;i<full.frames;i++){
        const t=(i+.375)/full.fps;
        const ref=sample(small,t,0);
        assert.deepEqual(ref,sample(full,t,3),name+' frame '+i);
        const actual=sample(parts,t,0);
        const sampleKey=(row,k)=>ref[row][k]*(1-ref[0][0])+ref[row][k+3]*ref[0][0];
        const y=sampleKey(10,2),l=sampleKey(14,3),r=sampleKey(15,3);
        const head=parts.headParts();
        assert.ok(Math.abs(head.glassesX-(8-.6*y))<1e-5);
        assert.ok(Math.abs(head.glassesY-(16+.8*y))<1e-5);
        for(const [u,v,a] of [[head.leftU,head.leftV,l],[head.rightU,head.rightV,r]]){
            assert.ok(Math.abs(u-(.8*Math.cos(a)-.6*Math.sin(a)))<1e-6);
            assert.ok(Math.abs(v-(.6*Math.cos(a)+.8*Math.sin(a)))<1e-6);
        }
        ref.splice(14,2);
        ref.splice(10,1);
        for(const j of [11,12])ref[j][0]--;
        assert.deepEqual(actual,ref,name+' 12 bones frame '+i);
    }
}
