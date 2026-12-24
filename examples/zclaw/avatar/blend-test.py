"""QEMU A/B test. Run from the repo root with -B build/claw --portraits."""
import shutil
import statistics
import tempfile
import time
from pathlib import Path
import demo

def benchmark(emu, token, pilot):
    for opacity in (78, 100):
        expected = None
        for indexed in (False, True, True, False):
            demo.send(token, dict(scene=2, daylight="day", indexed=indexed,
                                  weather=dict(speed=0, opacity=opacity)))
            time.sleep(1.7)
            samples = demo.send(token, {})["samples"][3:]
            assert len(samples) >= 20, len(samples)
            frame = demo.pixels(emu)
            if expected is None:
                expected = frame
            if frame != expected:
                diff = [n//2 for n,(a,b) in enumerate(zip(frame,expected)) if a!=b]
                print(len(diff),diff[:10],diff[-10:])
            assert expected == frame, "RGB565 output differs"
            print(opacity, "dynamic" if indexed else "baked", len(samples),
                  "median us", round(statistics.median(samples)*1000, 2), flush=True)

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        local = Path(temp)
        shutil.copytree(demo.here/"layers", local/"layers")
        shutil.copyfile(demo.here/"README.md", local/"README.md")
        for module in ("characters","shared"):
            shutil.copytree(demo.here/module, local/module)
        shutil.copyfile(demo.here/"Companion.js",local/"Companion.js")
        clouds = local/"shared/clouds.js"
        src = clouds.read_text(encoding="utf-8")
        src = src.replace("const entries=17,", "export let indexed=true,samples=[];const entries=17,")
        src = src.replace("if(p.weather){", """if(typeof p.indexed==="boolean"){
            indexed=p.indexed; samples=[];cloudDirty=true;
        }
        if(p.weather){""")
        src = src.replace("function buildClouds(height){", """function buildClouds(height){
            state=1234;refillTape();previousForm=-1;""")
        # Compare dynamic offsets against an atlas with those offsets baked in.
        src = src.replace("function bakeBank(i){", """const indices=new Uint8Array(7*84*21);
        function bakeBank(i){
            indices.fill(0,i*84*21,(i+1)*84*21);""")
        src = src.replace("if(value!==shade){", """if(j<rows)indices[(i*84+x)*21+j]=value;
            if(value!==shade){""")
        src = src.replace("lightDirty=false;", """if(!indexed){
            for(let i=0;i<7;i++){
                const stride=widths[i]>>2;
                for(let x=0;x<widths[i]/2;x++)for(let r=0;r<heights[i]/2;r++){
                    const idx=indices[(i*84+x)*21+r];
                    if(!idx)continue;
                    const offset=tiles[i][(r>>1)*stride+(x>>1)];
                    const v=idx+offset;
                    sheet.fillRect(sx[i]+2*x,sy[i]+2*r,2,2,((v>>5)<<10)|((v&31)<<3));
                }
            }
        }
        lightDirty=false;""")
        src = src.replace("table.buffer,tiles[i].buffer","table.buffer,indexed?tiles[i].buffer:undefined")
        clouds.write_text(src,encoding="utf-8")
        city = local/"shared/city.js"
        src = 'import {samples} from "./clouds.js";\n'+city.read_text(encoding="utf-8")
        src = src.replace("return {daylight,", "return {samples,daylight,")
        src = src.replace("if(opacity)drawBanks(ctx,opacity);", """const begin=performance.now();
            drawBanks(ctx,opacity);
            if(samples.length<60)samples.push(performance.now()-begin);
            return;""")
        city.write_text(src,encoding="utf-8")
        motion = local/"shared/motion.js"
        src = motion.read_text(encoding="utf-8").replace("scene.backdrop(ctx,t);","return scene.backdrop(ctx,t);")
        motion.write_text(src,encoding="utf-8")
        demo.here = local
        demo.portraits = benchmark
        demo.main()
