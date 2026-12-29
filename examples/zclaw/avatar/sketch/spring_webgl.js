// Spring River (the fox's chat backdrop). Supply the text of spring.c so
// the native oracle and WebGL 1 use the same GLSL. No C is evaluated.
//
// const gl = canvas.getContext("webgl", {alpha:false, antialias:false});
// const source = await (await fetch("./spring.c")).text();
// const river = createSpring(gl, source, {seed:1, start:1264});
// river.draw(0); river.draw(1/30); ... river.dispose();
//
// Use a dedicated context with a 304x108 drawing buffer for the chat crop.
// draw takes elapsed seconds, and optional left/right/up/hold bits 1/2/4/8.
// The optional onPass hook runs after submission, not after GPU completion.

const edges = [0,240,420,720,1020,1200,1380,1500,1620,1800];
const samples = [167,302,603,845,1122,1264,1410,1566,1717];
const groups = [0,1,0,0,2,2,2,1,1];
const W = 320, H = 128;

function sources(text) {
    const raw = {};
    const pattern = /static const char \*(\w+)\s*=\s*R"\(([\s\S]*?)\)";/g;
    for (let m; (m = pattern.exec(text));) raw[m[1]] = m[2];
    function join(...names) {
        return names.map(name => {
            if (!raw[name]) throw Error("Missing spring.c shader " + name);
            return raw[name];
        }).join("\n");
    }
    const result = {};
    for (const [group, parts] of [["tide","infinite"],["willow"],["crossing","flight"]].entries()) {
        const tail = group === 2 ? ["finish"] : ["seam","finish"];
        result["landscape"+group] = join("preamble", ...parts, "dispatch", ...tail)
            + "\nvoid main(){mainImage(gl_FragColor,gl_FragCoord.xy);}\n";
    }
    for (const name of ["stamp","mirror","black","wake"]) result[name] = join(name+"Src");
    // The only texelFetch in the sketch uses nearest-filtered level 0.
    result.sheet = "uniform vec2 iResolution;\n" + join("sheetSrc").replace(
        /texelFetch\((paper|brush),(p(?:[+-]ivec2\(\d,\d\))?),0\)/g,
        "texture2D($1,(vec2($2)+.5)/vec2(320.,128.))");
    if (result.sheet.includes("texelFetch")) throw Error("Unsupported spring.c texture lookup");
    return result;
}

function scramble(x) {
    x = Math.imul(x ^ (x >>> 16), 0x7feb352d);
    x = Math.imul(x ^ (x >>> 15), 0x846ca68b);
    return (x ^ (x >>> 16)) >>> 0;
}
function ease(x) {
    x = Math.min(1,Math.max(0,x));
    return x*x*(3-2*x);
}

export function createSpring(gl, text, options = {}) {
    if (!gl) throw Error("WebGL 1 required");
    const src = sources(text);
    const {start=-1, onPass, chat=gl.drawingBufferWidth===304 && gl.drawingBufferHeight===108} = options;
    if (!Number.isFinite(start) || start >= 1800) throw RangeError("Invalid start time");
    let seed = options.seed >>> 0 || scramble(Date.now());
    const pick = i => (scramble(seed + Math.imul(i,0x9e3779b1)) >>> 8) / 16777216;
    const phase = () => ((Math.imul(seed,1664525)+1013904223) >>> 8)*(.31/16777216);
    let elapsed = start < 0 ? pick(81)*1800 : start;
    const programs = {}, targets = {};
    let vertex, buffer, disposed = false;
    function dispose() {
        if (disposed) return;
        disposed = true;
        gl.useProgram(null);
        for (const {program} of Object.values(programs)) gl.deleteProgram(program);
        for (const {texture,fbo} of Object.values(targets)) {
            gl.deleteFramebuffer(fbo);
            gl.deleteTexture(texture);
        }
        if (vertex) gl.deleteShader(vertex);
        if (buffer) gl.deleteBuffer(buffer);
    }
    function compile(kind, name, code) {
        const shader = gl.createShader(kind);
        if (!shader) throw Error("Cannot allocate " + name);
        gl.shaderSource(shader, code);
        gl.compileShader(shader);
        if (!gl.getShaderParameter(shader,gl.COMPILE_STATUS)) {
            const log = gl.getShaderInfoLog(shader);
            gl.deleteShader(shader);
            throw Error(name+" "+log);
        }
        return shader;
    }
    function prepareProgram(name) {
        if (programs[name]) return programs[name];
        const fs = compile(gl.FRAGMENT_SHADER,name,"precision highp float;\n"+src[name]);
        const program = gl.createProgram();
        if (!program) {
            gl.deleteShader(fs);
            throw Error("Cannot allocate program "+name);
        }
        gl.attachShader(program,vertex);
        gl.attachShader(program,fs);
        gl.deleteShader(fs);
        gl.bindAttribLocation(program,0,"pos");
        gl.linkProgram(program);
        if (!gl.getProgramParameter(program,gl.LINK_STATUS)) {
            const log = gl.getProgramInfoLog(program);
            gl.deleteProgram(program);
            throw Error(name+" "+log);
        }
        gl.useProgram(program);
        const loc = n => gl.getUniformLocation(program,n);
        const samplers = {
            sheet:["paper","brush"], mirror:["wings","brushPaper","fieldTex","previous"],
            wake:["paperTex","fieldTex"]
        };
        (samplers[name] || []).forEach((n,i) => gl.uniform1i(loc(n),i));
        const uniforms = name.startsWith("landscape") ? ["cue","moon","form","wind","brush"] :
            name==="sheet" ? ["control","cue"] : ["moon","cue"];
        return programs[name] = {program, locations:uniforms.map(loc), size:loc("iResolution")};
    }
    function target(name) {
        if (targets[name]) return targets[name];
        const t = targets[name] = {texture:gl.createTexture(),fbo:gl.createFramebuffer()};
        if (!t.texture || !t.fbo) throw Error("Cannot allocate target "+name);
        gl.bindTexture(gl.TEXTURE_2D,t.texture);
        gl.texImage2D(gl.TEXTURE_2D,0,gl.RGBA,W,H,0,gl.RGBA,gl.UNSIGNED_BYTE,null);
        for (const p of [gl.TEXTURE_WRAP_S,gl.TEXTURE_WRAP_T])
            gl.texParameteri(gl.TEXTURE_2D,p,gl.CLAMP_TO_EDGE);
        gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,gl.NEAREST);
        gl.bindFramebuffer(gl.FRAMEBUFFER,t.fbo);
        gl.framebufferTexture2D(gl.FRAMEBUFFER,gl.COLOR_ATTACHMENT0,gl.TEXTURE_2D,t.texture,0);
        if (gl.checkFramebufferStatus(gl.FRAMEBUFFER)!==gl.FRAMEBUFFER_COMPLETE)
            throw Error("Incomplete FBO "+name);
        return t;
    }
    function pass(dst,name,u,inputs=[],linear=0) {
        const {program,locations,size} = prepareProgram(name);
        const fbo = dst ? target(dst).fbo : null;
        const w = dst ? W : gl.drawingBufferWidth, h = dst ? H : gl.drawingBufferHeight;
        const textures = inputs.map(target);
        gl.bindFramebuffer(gl.FRAMEBUFFER,fbo);
        gl.viewport(0,0,w,h);
        gl.useProgram(program);
        for (let i=0;i<textures.length;i++) {
            if (dst===inputs[i]) throw Error("Texture feedback on "+dst);
            const t = textures[i], filter = i<linear ? gl.LINEAR : gl.NEAREST;
            gl.activeTexture(gl.TEXTURE0+i);
            gl.bindTexture(gl.TEXTURE_2D,t.texture);
            if (t.filter!==filter) {
                gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,filter);
                gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MAG_FILTER,filter);
                t.filter=filter;
            }
        }
        if (size!==null) gl.uniform2f(size,w,h);
        locations.forEach((loc,i) => {
            if (loc!==null) gl.uniform4f(loc,u[4*i],u[4*i+1],u[4*i+2],u[4*i+3]);
        });
        gl.drawArrays(gl.TRIANGLES,0,3);
        if (onPass) onPass(name,dst || "screen");
    }
    try {
        vertex=compile(gl.VERTEX_SHADER,"vertex",
            "attribute vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}");
        buffer=gl.createBuffer();
        if (!buffer) throw Error("Cannot create fullscreen triangle");
        gl.bindBuffer(gl.ARRAY_BUFFER,buffer);
        gl.bufferData(gl.ARRAY_BUFFER,new Float32Array([-1,-1,3,-1,-1,3]),gl.STATIC_DRAW);
        gl.vertexAttribPointer(0,2,gl.FLOAT,false,0,0);
        gl.enableVertexAttribArray(0);
        for (const flag of [gl.BLEND,gl.DITHER,gl.CULL_FACE,gl.DEPTH_TEST,gl.SCISSOR_TEST,gl.STENCIL_TEST])
            gl.disable(flag);
        prepareProgram("sheet");
        target("picture");
    } catch (e) {
        dispose();
        throw e;
    }

    let last=-1, side=0, credit=0, loaded, preparing, prepared=0, darkReady=false;
    let brushSeed, previous=0, held=false, clock;
    const pigment=new Float32Array(4);
    const sheet = n => "sheet"+n;
    const present = (fade=0) => pass(null,"sheet",[fade,0,-2,0,0,0,0,0],
        ["picture",fade ? sheet(side) : "picture"]);
    function wetBrush() {
        pigment.set([1.6,1.12,.13*pick(39),0]);
        let water=.45+.52*pick(38);
        for (let j=0;j<5;j++) {
            let flow=0;
            for (let k=0;k<3;k++) {
                const flux=.14*water*(pigment[k]-pigment[k+1]);
                pigment[k]+=flow-flux;
                flow=flux;
            }
            pigment[3]+=flow;
            water*=.8;
        }
        brushSeed=seed;
    }
    function prepare(i,v) {
        if (edges[i+1]-elapsed>12) return;
        prepareProgram("landscape"+groups[(i+1)%9]);
        if (i!==4) return;
        prepareProgram("stamp");
        prepareProgram("mirror");
        if (preparing!==seed) { prepared=0; preparing=seed; }
        if (prepared===3) return;
        const u=[v[4],v[5],v[6],v[7],-prepared,phase(),v[2],v[3]];
        if (prepared<2) pass(prepared?"field":"stamp","stamp",u);
        else pass(sheet(1),"sheet",[0,1,-1,0,0,0,0,0],[sheet(0),"stamp"]);
        prepared++;
    }
    function glass(s,v) {
        if (s>=102) prepareProgram("black");
        if (s>=161) prepareProgram("wake");
        if (prepared===3 && preparing===seed && s<23) {
            loaded=seed; credit=0; side=1; last=s; darkReady=false;
        }
        prepared=0;
        const u=[v[4],v[5],v[6],v[7],s,phase(),v[2],v[3]];
        const reset=last<0 || loaded!==seed || s<last;
        if (reset) {
            if (s<173) pass("stamp","stamp",u);
            u[4]=-1;
            pass("field","stamp",u);
            u[4]=s;
            loaded=seed; credit=0; side=0; darkReady=false;
        }
        u[5]=1.8*ease((177-s)/3);
        if (!reset && s>last) credit=Math.min(4,credit+(s-last)*24);
        const steps=reset ? (s>27?5:1) : Math.floor(credit);
        if (!reset) credit-=steps;
        if (s<173 && (reset || (s>=24 && last<57))) {
            for (let i=0;i<steps;i++) {
                const wet=[reset?s:s-(steps-1-i)/24,reset && i===0?1:0,-1,0,0,0,0,0];
                pass(sheet(1-side),"sheet",wet,[sheet(side),"stamp"]);
                side=1-side;
            }
        }
        if (!darkReady && s>=60 && programs.black) {
            pass(sheet(1-side),"black",u);
            darkReady=true;
        }
        last=s;
        if (s>=173) {
            pass("picture","wake",u,[sheet(1-side),"field"]);
        } else {
            if (s<28) pass(sheet(1-side),"landscape2",v);
            // Mid-scene previous aliases field. WebGL 1 filtering belongs to
            // the texture, so keep linear for both. Previous samples centres.
            const alias=s>=28 && s<114;
            pass("picture","mirror",u,["stamp",sheet(side),"field",alias?"field":sheet(1-side)],alias?4:3);
        }
        present();
    }

    function moonX() {
        return chat ? 144+(2*pick(1)-1)*(11-pick(3)*10) : 103+pick(1)*69;
    }
    const scene = () => groups.findIndex((_,i) => elapsed<edges[i+1]);
    function draw(time,keys=0) {
        if (disposed || !Number.isFinite(time)) throw Error("Invalid Spring frame");
        const tap=keys & ~previous;
        previous=keys;
        if (tap&8) held=!held;
        if (tap&4) seed=scramble(seed+1);
        if (tap&3) elapsed=samples[(scene()+((tap&1)?8:1))%9];
        else if (!held && clock!==undefined) elapsed+=Math.max(0,time-clock);
        clock=time;
        if (elapsed>=1800) {
            seed=(seed+Math.floor(elapsed/1800))>>>0;
            elapsed%=1800;
        }
        if (seed!==brushSeed) wetBrush();
        const i=scene(), s=elapsed-edges[i], program="landscape"+groups[i];
        prepareProgram(program);
        const x=moonX(), y=28+pick(2)*18, r=14+pick(3)*10, h=60+pick(4)*11;
        const u=new Float32Array([i,s,pick(5)*21,pick(6)*34, x,y,r,h, x,y,0,0,
            -.11-.13*pick(7),5+pick(8)*9,pick(9),s*.75,...pigment]);
        if (i===0) u[5]=h+r-(h+r-y)*ease((s-108)/122);
        if (i===1 || i>=7) {
            const a=i===8?s+120:s;
            u[15]=a*.75;
            u[8]=-4-11*pick(10)-a*.07;
            u[9]=62+pick(11)*27;
            if (i>=7) {
                u[13]+=4*Math.sin(a*.048);
                u[5]=y+(h+r+8-y)*ease((a-85)/110);
            }
            if (i===8) {
                const fall=ease((s-151)/27);
                u[10]=40+15*fall;
                u[11]=10-7*fall;
                seed++;
                u[4]+=(moonX()-x)*fall;
                seed--;
            }
        }
        if (i===2) u[6]+=185*ease((s-182)/110);
        if (i===4 || i===5) {
            const a=i===4?s:180+s;
            u[1]=a;
            u[8]=254+pick(12)*44-(1.02+pick(13)*.49)*a;
            u[9]=h+11+pick(14)*17+1.1*Math.sin(a*.74);
            u[10]=4+22*ease(a/110);
            u[11]=1.4+pick(15)*.65;
            u[12]=.38*pick(16)-.19;
            u[13]=pick(17)>.5?1:-1;
            u[14]=a*1.55-45;
            u[15]=pick(18)*48-a*.4;
        } else prepared=0;
        prepare(i,u);
        if (i===5 || (i===6 && s<6)) {
            glass(i===5?s:s+180,u);
            return;
        }
        if (i===6) {
            u[8]=(s-16)*19-30;
            u[9]=31+pick(20)*21+8*Math.sin(s*.48);
            u[10]=1.32-.94*ease((s-40)/43);
            u[12]=18+pick(21)*10;
            u[13]=4+pick(22)*6;
            if (s>=87) {
                const j=s<100?0:s<110?1:2, n=640+j*256;
                u[8]=x+[ -20,40,-50 ][j]+16*(pick(n+1)-.5);
                u[9]=h+13+pick(n+2)*4;
                u[10]=[53,68,49][j]+12*pick(n+5);
                u[11]=[34,24,38][j]+5*pick(n+3);
                u[12]=[91.55,102.3,113.1][j];
                u[13]=[1.54,1.26,1.7][j]+pick(n+4)*.13;
                u[14]=j===1?-1:1;
                if (chat) u[8]=144+16*(pick(n+1)-.5)-.5*u[10]*u[14];
                u[15]=6*pick(n+7);
            } else u.set([200,1,1,0],12);
            if (s<13) {
                glass(s+180,u);
                pass(sheet(side),program,u);
                present(ease((s-6)/7));
                return;
            }
        }
        last=-1;
        pass("picture",program,u);
        present();
    }
    return {draw,dispose};
}
