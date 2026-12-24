// Installed only in a foreground GUI session. Callbacks stay in this realm.
((publish,surface) => {
    const tags = new Map();
    const Fragment = ({children}) => children;
    const createElement = (component, props, ...children) => {
        const args = {...props};
        if (children.length) args.children = children.length === 1 ? children[0] : children;
        if (tags.has(component)) return {kind:tags.get(component), props:args};
        return component(args);
    };
    // Both APIs record the same clipped paths. Only the current VM can run draw().
    const h = createElement, clamp = (x,a,b) => Math.max(a,Math.min(b,x));
    function rgb(c) {
        if (typeof c === "string" && /^#[0-9a-f]{6}$/i.test(c)) return parseInt(c.slice(1),16);
        if (Number.isInteger(c) && c >= 0 && c <= 0xffffff) return c;
        throw TypeError("Expected RGB or #rrggbb");
    }
    function coord(x) {
        if (!Number.isFinite(x) || Math.abs(x)>2048) throw RangeError("Coordinate");
        return Math.round(x);
    }
    function drawing({width=304,height=60,draw}) {
        if (!Number.isInteger(width) || !Number.isInteger(height) ||
            !(width>0 && width<=320 && height>0 && height<=170)) throw RangeError("Canvas size");
        let matrix = [1,0,0,1,0,0], clip = [0,0,width,height].map(coord);
        const stack = [], words = [], paths = [];
        const point = (x,y) => {
            const [a,b,c,d,e,f] = matrix;
            return [a*x+c*y+e,b*x+d*y+f];
        };
        function emit(line,paint,pts) {
            if (!pts.length || paint === "none") return;
            const stops = Array.isArray(paint) ? paint : [paint,paint];
            const n = line < 0 ? pts.length-2 : pts.length/2;
            if (n>128 || words.length+pts.length+9>4096) throw RangeError("Drawing limit");
            words.push(line,n,rgb(stops[0]),line<0 ? ctx.fontSize : rgb(stops[1]),
                coord(255*clamp(ctx.globalAlpha,0,1)),...clip,...pts.map(coord));
        }
        function curve(controls) {
            if (!paths.length) throw Error("Missing moveTo");
            const path = paths[paths.length-1], start = path.slice(-2);
            for (let j=1;j<=12;j++) {
                const t=j/12, v=[start,...controls].flat();
                for (let n=v.length-2;n>0;n-=2)
                    for (let i=0;i<n;i++) v[i]+=(v[i+2]-v[i])*t;
                path.push(v[0],v[1]);
            }
        }
        const ctx = {
            fillStyle:0xffffff,strokeStyle:0xffffff,lineWidth:1,globalAlpha:1,fontSize:10,
            save() {
                if (stack.length>=16) throw RangeError("Transform stack");
                stack.push([matrix,clip,this.fillStyle,this.strokeStyle,this.lineWidth,this.globalAlpha,this.fontSize]);
            },
            restore() {
                if (stack.length) [matrix,clip,this.fillStyle,this.strokeStyle,this.lineWidth,this.globalAlpha,this.fontSize]=stack.pop();
            },
            transform(a,b,c,d,e,f) {
                const [u,v,w,z]=matrix;
                matrix=[u*a+w*b,v*a+z*b,u*c+w*d,v*c+z*d,...point(e,f)];
            },
            translate(x,y) { this.transform(1,0,0,1,x,y); },
            scale(x,y=x) { this.transform(x,0,0,y,0,0); },
            rotate(r) { const c=Math.cos(r),s=Math.sin(r); this.transform(c,s,-s,c,0,0); },
            clipRect(x,y,w,h) {
                const [a,b]=point(x,y),[c,d]=point(x+w,y+h);
                clip=[Math.max(clip[0],a),Math.max(clip[1],b),Math.min(clip[2],c),Math.min(clip[3],d)].map(coord);
            },
            beginPath() { paths.length=0; },
            moveTo(x,y) { paths.push(point(x,y)); },
            lineTo(x,y) {
                if (!paths.length) return this.moveTo(x,y);
                paths[paths.length-1].push(...point(x,y));
            },
            closePath() {
                const p=paths[paths.length-1];
                if (p) p.push(p[0],p[1]);
            },
            quadraticCurveTo(a,b,x,y) { curve([point(a,b),point(x,y)]); },
            bezierCurveTo(a,b,c,d,x,y) { curve([point(a,b),point(c,d),point(x,y)]); },
            arc(x,y,r,start,end) {
                const sweep=clamp(end-start,-2*Math.PI,2*Math.PI);
                const n=Math.max(2,Math.ceil(Math.abs(sweep)*8));
                for (let i=0;i<=n;i++) {
                    const angle=start+sweep*i/n;
                    this.lineTo(x+r*Math.cos(angle),y+r*Math.sin(angle));
                }
            },
            fill() { for (const p of paths) emit(0,this.fillStyle,p); },
            stroke() { for (const p of paths) emit(coord(clamp(this.lineWidth,1,12)),this.strokeStyle,p); },
            fillRect(x,y,w,h) { emit(0,this.fillStyle,[...point(x,y),...point(x+w,y),...point(x+w,y+h),...point(x,y+h)]); },
            strokeRect(x,y,w,h) {
                emit(coord(clamp(this.lineWidth,1,12)),this.strokeStyle,
                    [...point(x,y),...point(x+w,y),...point(x+w,y+h),...point(x,y+h),...point(x,y)]);
            },
            fillText(text,x,y) {
                if (String(text).length) emit(-1,this.fillStyle,[...point(x,y),...new TextEncoder().encode(String(text))]);
            }
        };
        draw(ctx);
        return new Int32Array(words).buffer;
    }

    function trace(ctx,d) {
        if (typeof d!=="string" || d.length>2048) throw TypeError("Path data");
        const tokens=d.match(/[a-z]|[-+]?(?:\d+\.?\d*|\.\d+)|[^\s,]/ig) || [];
        let i=0,cmd,x=0,y=0,x0=0,y0=0;
        function num() {
            const n=Number(tokens[i++]);
            if (!Number.isFinite(n)) throw Error("Path number");
            return n;
        }
        while (i<tokens.length) {
            if (/^[a-z]$/i.test(tokens[i])) cmd=tokens[i++];
            if (!cmd) throw Error("Path command");
            const rel=cmd===cmd.toLowerCase(), X=()=>num()+(rel?x:0), Y=()=>num()+(rel?y:0);
            switch(cmd.toUpperCase()) {
            case "M": x0=x=X(); y0=y=Y(); ctx.moveTo(x,y); cmd=rel?"l":"L"; break;
            case "L": ctx.lineTo(x=X(),y=Y()); break;
            case "H": ctx.lineTo(x=X(),y); break;
            case "V": ctx.lineTo(x,y=Y()); break;
            case "Q": ctx.quadraticCurveTo(X(),Y(),x=X(),y=Y()); break;
            case "C": ctx.bezierCurveTo(X(),Y(),X(),Y(),x=X(),y=Y()); break;
            case "Z": ctx.closePath(); x=x0; y=y0; cmd=""; break;
            default: throw Error("Unsupported path command "+cmd);
            }
        }
    }
    function paint(ctx,child,depth=0) {
        if (depth>16) throw RangeError("SVG depth");
        if (child==null || typeof child==="boolean") return;
        if (Array.isArray(child)) { for (const c of child) paint(ctx,c,depth+1); return; }
        const {shape,props:p}=child;
        if (!shape) throw Error("Expected SVG shape");
        ctx.save();
        if (p.transform) ctx.transform(...p.transform);
        if (p.clip) ctx.clipRect(...p.clip);
        ctx.globalAlpha*=p.opacity??1;
        if (p.fill!=null) ctx.fillStyle=p.fill;
        if (p.stroke!=null) ctx.strokeStyle=p.stroke;
        if (p.strokeWidth!=null) ctx.lineWidth=p.strokeWidth;
        const {x=0,y=0,width:w,height:h}=p;
        ctx.beginPath();
        switch(shape) {
        case "G": paint(ctx,p.children,depth+1); break;
        case "Rect": ctx.fillRect(x,y,w,h); ctx.strokeRect(x,y,w,h); break;
        case "Circle": ctx.arc(p.cx,p.cy,p.r,0,2*Math.PI); break;
        case "Line": ctx.moveTo(p.x1,p.y1); ctx.lineTo(p.x2,p.y2); break;
        case "Polygon": trace(ctx,"M"+p.points+" Z"); break;
        case "Path": trace(ctx,p.d); break;
        case "SvgText": ctx.fontSize=p.size??10; ctx.fillText(p.children,x,y); break;
        default: throw Error("Unknown shape");
        }
        if (shape!=="G") { ctx.fill(); ctx.stroke(); }
        ctx.restore();
    }
    function Svg({width=304,height=60,viewBox,children}) {
        return h(Canvas,{width,height,draw(ctx) {
            if (viewBox) {
                const [x,y,w,h]=viewBox.trim().split(/[\s,]+/).map(Number);
                if (!(w>0 && h>0)) throw Error("Invalid viewBox");
                const s=Math.min(width/w,height/h);
                ctx.translate((width-w*s)/2,(height-h*s)/2);
                ctx.scale(s);
                ctx.translate(-x,-y);
            }
            ctx.strokeStyle="none";
            paint(ctx,children);
        }});
    }
    for (const shape of ["G","Rect","Circle","Line","Polygon","Path","SvgText"])
        globalThis[shape]=props=>({shape,props});
    function Grid({columns=2,gap=4,children}) {
        const items=[children].flat(16), rows=[];
        if (!Number.isInteger(columns) || columns<1 || columns>12) throw RangeError("columns");
        for (let i=0;i<items.length;i+=columns)
            rows.push(h(Row,{gap},Array.from({length:columns},(_,j)=>h(Column,null,items[i+j]))));
        return h(Column,{gap},rows);
    }
    function ScrollView({children,...props}) {
        return List({...props,items:[children].flat(16),renderItem:v=>v});
    }
    function List({items,renderItem,offset=0,limit=3,...props}) {
        const n=clamp(limit|0,1,32), first=clamp(offset|0,0,Math.max(0,items.length-n));
        const children=items.slice(first,first+n).map((v,i)=>renderItem(v,first+i));
        return h(Column,{gap:props.gap??2},children,items.length>n &&
            h(Row,{gap:4},h(Button,{disabled:!first,onPress:()=>props.onScroll(first-1)},"Up"),
                h(Button,{disabled:first+n>=items.length,onPress:()=>props.onScroll(first+1)},"Down")));
    }
    function Toggle({value,label="",onChange}) {
        return h(Button,{onPress:()=>onChange(!value)},label+(value?" [ON]":" [OFF]"));
    }
    function Slider({value,min=0,max=100,step=1,label="",onChange}) {
        if (!(max>min && step>0)) throw RangeError("Slider range");
        return h(globalThis.Adjust,{onPress:k=>onChange(clamp(value+(k===1?-step:step),min,max))},
            "< "+label+" "+value+" >");
    }
    function Input({value,placeholder="",maxLength=32,onChange,onSubmit,onPage,onMode}) {
        const options=(typeof onPage==="function"?1:0)|(typeof onMode==="function"?2:0);
        return h(globalThis.EditField,{options,onPress:k=>{
            if (!k) return onSubmit?.(value);
            if (k===1 || k===2) return onPage?.(k===1 ? -1 : 1);
            if (k===3 || k===4) return onMode?.(k===3?"approval":"workspace");
            if (k===8) onChange([...value].slice(0,-1).join(""));
            else {
                const next=value+(typeof k==="string"?k:String.fromCharCode(k));
                if (next.length<=Math.min(96,maxLength)) onChange(next);
            }
        }},value ? value.slice(-24)+"_" : placeholder+"_");
    }
    function Tabs({labels,index,onChange,children}) {
        return h(Column,{gap:4},h(Row,{gap:3},labels.map((s,i)=>
            h(Button,{onPress:()=>onChange(i)},i===index?"["+s+"]":s))),[children].flat()[index]);
    }
    function Modal({open,title,children,onClose}) {
        if (!open) return null;
        return {modal:h(Box,{padding:6,gap:5,background:0x203049},
            h(Text,{color:0x5be8c1},title),children,h(Button,{onPress:onClose},"Close"))};
    }
    function Progress({value,max=100,width=240,height=8,color=0x5be8c1}) {
        if (!(max>0)) throw RangeError("Progress range");
        return h(Canvas,{width,height,draw(c) {
            c.fillStyle=0x283a52; c.fillRect(0,0,width,height);
            c.fillStyle=color; c.fillRect(0,0,width*clamp(value/max,0,1),height);
        }});
    }
    function Chart({values,min=0,max=100,width=240,height=40,color=0x5be8c1}) {
        return h(Canvas,{width,height,draw(c) {
            if (!values.length || values.length>128 || !(max>min)) throw RangeError("Chart range");
            c.strokeStyle=color; c.lineWidth=2;
            values.forEach((v,i)=>c.lineTo(1+i*(width-3)/Math.max(1,values.length-1),
                1+(height-3)*(1-clamp((v-min)/(max-min),0,1))));
            c.stroke();
        }});
    }
    function Image({rows,palette,scale=1}) {
        if (!Number.isInteger(scale) || scale<1) throw RangeError("Image scale");
        return h(Canvas,{height:rows.length*scale,draw(c) {
            rows.forEach((row,y)=>{
                for (let i=0,j;i<row.length;i=j) {
                    for (j=i+1;j<row.length && row[j]===row[i];j++) {}
                    if (Object.hasOwn(palette,row[i])) {
                        c.fillStyle=palette[row[i]];
                        c.fillRect(i*scale,y*scale,(j-i)*scale,scale);
                    }
                }
            });
        }});
    }
    function Icon({d,size=20,color=0x5be8c1}) {
        return h(Svg,{width:size,height:size,viewBox:"0 0 24 24"},h(Path,{d,fill:color}));
    }
    Object.assign(globalThis,{Svg,Grid,ScrollView,List,Input,Toggle,Slider,Tabs,Modal,Progress,Chart,Image,Icon,
        Box:props=>h(Column,props)});
    function findModal(child,depth=0) {
        if (depth>16) throw RangeError("UI nesting");
        if (Array.isArray(child)) {
            for (const c of child) {
                const m=findModal(c,depth+1);
                if (m) return m;
            }
        } else if (child?.modal) return child.modal;
        else if (child?.props) return findModal(child.props.children,depth+1);
    }
    // Slot zero is the visible work surface. Cached layers belong to this
    // VM only. No argument arrays or command lists on the frame path.
    const layers=[null,null,null];
    class FrameContext {
        constructor(slot,w,h) {
            surface(0,slot,w,h);
            this.index=slot;
            this.width=w;
            this.height=h;
            layers[slot]=this;
            Object.freeze(this);
        }
        get slot() {
            if (layers[this.index]!==this) throw Error("Canvas closed");
            return this.index;
        }
        clear(rgb) { surface(3,this.slot,rgb); }
        strokeQuad(x,y,cx,cy,ex,ey,width,color) {
            const w=clamp(Math.round(width*4),0,255);
            surface(16,this.slot,Math.round(x*16),Math.round(y*16),Math.round(cx*16),
                Math.round(cy*16),Math.round(ex*16),Math.round(ey*16),(color&0xffffff)|(w<<24));
        }
        fillTriangle(x,y,u,v,x2,y2,color,alpha=255) {
            surface(14,this.slot,x,y,u,v,x2,y2,(color&0xffffff)|(clamp(alpha,0,255)<<24));
        }
        fillOval(x,y,rx,ry,color,shear=0) {
            surface(13,this.slot,Math.round(x*4096),Math.round(y*4096),Math.round(rx*4096),
                Math.round(ry),Math.round(shear*4096),color);
        }
        drawLabel(text,x,y,width,color,zoom=1) {
            surface(12,this.slot,x,y,width,color,zoom,text);
        }
        drawIndexed(src,x,y,sx,sy,w,h,table,offsets) {
            if (src instanceof OffscreenCanvas) src=src.context;
            if (!src || !src.slot || layers[src.slot]!==src) throw Error("Image closed");
            if (offsets===undefined) surface(15,this.slot,x,y,w,h,src.slot,sx,sy,table);
            else surface(15,this.slot,x,y,w,h,src.slot,sx,sy,table,offsets);
        }
        drawKeyed(src,x,y,sx,sy,w,h,alpha=255) {
            if (src instanceof OffscreenCanvas) src=src.context;
            if (!src || !src.slot || layers[src.slot]!==src) throw Error("Image closed");
            surface(11,this.slot,x,y,w,h,src.slot+4*Math.round(clamp(alpha,0,255)),sx,sy);
        }
        poseRig(rows,phase) {
            if (!Number.isFinite(phase) || phase<0 || phase>1) throw RangeError("Rig phase");
            surface(10,this.slot,Math.round(phase*65536),rows);
        }
        drawSprite(data,x,y,w,h,angle=0,split=0) {
            if (split!==0) {
                if (!Number.isFinite(split)||Math.abs(split)>.5) throw RangeError("Sprite split");
                return surface(9,this.slot,Math.round(x*16),Math.round(y*16),Math.round(w*16),Math.round(h*16),
                    Math.round(4096*Math.cos(angle)),Math.round(4096*Math.sin(angle)),Math.round(split*4096),data);
            }
            surface(9,this.slot,Math.round(x*16),Math.round(y*16),Math.round(w*16),Math.round(h*16),
                Math.round(4096*Math.cos(angle)),Math.round(4096*Math.sin(angle)),data);
        }
        drawSpriteMesh(data,xy,cols,rows,mirror=false) {
            surface(17,this.slot,mirror?1:0,0,cols,rows,data,xy);
        }
        drawMesh(texture,w,h,xy,cols,rows) {
            surface(8,this.slot,w,h,cols,rows,texture,xy);
        }
        fillRect(x,y,w,h,rgb) { surface(4,this.slot,x,y,w,h,rgb); }
        fillCircle(x,y,r,rgb) { surface(5,this.slot,x,y,r,rgb); }
        drawLine(x,y,u,v,rgb) { surface(6,this.slot,x,y,u,v,rgb); }
        drawImage(src,x,y,sx=0,sy=0,w=src.width,h=src.height) {
            if (src instanceof OffscreenCanvas) src=src.context;
            if (!src || !src.slot || layers[src.slot]!==src) throw Error("Image closed");
            surface(7,this.slot,x,y,w,h,src.slot,sx,sy);
        }
    }
    class OffscreenCanvas {
        constructor(width,height) {
            const slot=layers[1] ? 2 : 1;
            if (layers[slot]) throw RangeError("Two cached layers maximum");
            this.context=new FrameContext(slot,width,height);
            this.width=width;
            this.height=height;
        }
        getContext(type) {
            if (type!=="2d") throw TypeError("Expected 2d");
            return this.context;
        }
        close() {
            const c=this.context;
            if (c && layers[c.index]===c) {
                surface(2,c.index);
                layers[c.index]=null;
                this.context=null;
            }
        }
    }
    let frame=null, rate=60, serial=0, pending=0, dispatching=false;
    const callbacks=new Array(16).fill(null), ids=new Array(16).fill(0);
    function schedule() { surface(1,0,frame || pending ? rate : 0); }
    function requestAnimationFrame(fn) {
        if (typeof fn!=="function") throw TypeError("Frame callback");
        const i=callbacks.indexOf(null);
        if (i<0) throw RangeError("Frame callback limit");
        callbacks[i]=fn;
        ids[i]=++serial;
        pending++;
        if (!dispatching) schedule();
        return serial;
    }
    function cancelAnimationFrame(id) {
        const i=ids.indexOf(id);
        if (i>=0 && callbacks[i]) {
            callbacks[i]=null;
            pending--;
            if (!dispatching) schedule();
        }
    }
    function animate(time) {
        dispatching=true;
        const through=serial;
        try {
            if (frame) frame(layers[0],time);
            for (let i=0;pending && i<16;i++) {
                const fn=callbacks[i];
                if (fn && ids[i]<=through) {
                    callbacks[i]=null;
                    pending--;
                    fn(time);
                }
            }
        } finally {
            dispatching=false;
            schedule();
        }
    }
    Object.assign(globalThis,{OffscreenCanvas,requestAnimationFrame,cancelAnimationFrame});
    let root, handlers = [], rendering = false;
    function redraw() {
        if (rendering) throw Error("Recursive redraw");
        if (!root) return;
        rendering = true;
        try {
            const actions = [];
            let count = 0, live=null;
            function visit(child, parent, depth) {
                if (depth > 16) throw RangeError("UI nesting exceeds 16");
                if (child == null || typeof child === "boolean") return;
                if (Array.isArray(child)) {
                    for (const c of child) visit(c,parent,depth+1);
                    return;
                }
                const {kind = 2, props = {children:child}} = child;
                const i = count++;
                if (kind===4 && props.onFrame) {
                    if (live || props.draw || typeof props.onFrame!=="function")
                        throw Error("One animated Canvas per view");
                    live=props;
                    publish(i,parent,8,0,0,props.height??60,0,"",false);
                    return;
                }
                const container = kind < 2 || kind === 5;
                const label = container || kind === 4 ? "" : [props.children].flat().join("");
                const enabled = (kind === 3 || kind >= 6) && !props.disabled;
                if (enabled && typeof props.onPress !== "function") throw TypeError("Missing onPress");
                actions[i] = enabled ? props.onPress : null;
                publish(i, parent, kind, props.padding ?? 0, props.gap ?? 0,
                        kind===4 ? props.height??60 : props.size??16,
                        container ? (props.background==null ? -1 : rgb(props.background)) : rgb(props.color??0xe9f0fa),
                        label, enabled, kind===4 ? drawing(props) : props.options??0);
                if (container) visit(props.children, i, depth+1);
            }
            const tree=root();
            visit(findModal(tree) ?? tree, -1, 0);
            if (live) {
                const w=live.width??304, h=live.height??60;
                if (!Number.isInteger(w) || !Number.isInteger(h) || ![15,30,60].includes(live.fps??60))
                    throw RangeError("Canvas size or fps");
                if (layers[0]?.width!==w || layers[0]?.height!==h) new FrameContext(0,w,h);
            }
            publish(count);
            handlers = actions;
            frame=live?.onFrame;
            rate=live?.fps??60;
            schedule();
        } finally { rendering = false; }
    }
    for (const [index,name] of ["Column","Row","Text","Button","Canvas","Stack","EditField","Adjust"].entries()) {
        const component = props => createElement(component,props);
        tags.set(component,index);
        globalThis[name] = component;
    }
    function Confirm({label,onAnswer,onPage}) {
        return createElement(globalThis.Button,{options:1,onPress:key=>{
            if (key===121 || key===110) onAnswer(key===121);
            else if (key===1 || key===2) onPage?.(key===1 ? -1 : 1);
        }},label);
    }
    Object.assign(globalThis,{UI:{createElement,Fragment,Confirm},redraw});
    return (index, app) => {
        if (index>=131072) handlers[index-131072]?.(app);
        else if (index===65536) animate(app);
        else if (index < 0) {
            if (typeof app !== "function") return false;
            root = app;
            redraw();
        } else if (index >>> 8) handlers[index & 255]?.(index >>> 8);
        else handlers[index]?.();
        return true;
    };
})
