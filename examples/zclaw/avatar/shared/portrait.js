import {c} from "./draw.js";
import {createRig,createCylinder,createEye,sprite,faceFrame,scale,offset} from "./motion.js";
const {sin,cos,atan2,min,max}=Math;

// Start on the first displayed frame. Keep the previous gesture's offset
// through interruptions, then ease it out over the new motion's first beat.
// The rig samples two key times and finally the actual display time.
export function createGesture(animate){
    const last={yaw:0,pitch:0,roll:0},from={yaw:0,pitch:0,roll:0};
    let start=0,pending=false;
    function reset(){
        last.yaw=last.pitch=last.roll=from.yaw=from.pitch=from.roll=0;
        pending=false;
    }
    function trigger(){pending=true}
    function begin(t){
        if(!pending)return;
        pending=false;
        start=t;
        from.yaw=last.yaw;from.pitch=last.pitch;from.roll=last.roll;
    }
    function apply(p,t){
        const age=max(0,t-start),u=min(1,age/.24);
        const fade=1-u*u*(3-2*u);
        const yaw=p.yaw,pitch=p.pitch,roll=p.roll;
        animate(p,age);
        p.yaw+=fade*from.yaw;
        p.pitch+=fade*from.pitch;
        p.roll+=fade*from.roll;
        last.yaw=p.yaw-yaw;last.pitch=p.pitch-pitch;last.roll=p.roll-roll;
    }
    return {trigger,begin,apply,reset};
}

// The head hinge is bone zero. Expand pairs once, in painter's order.
// Head children use 3D rest positions. Face children share the skin surface
// and keep their local X until mesh projection (or point projection for VG).
export function createPortrait({motion,contour,layers}){
    const {radius,depth,cols=12,profile}=contour;
    const face=createCylinder(radius,depth,cols);
    const skin=createCylinder(radius,depth,cols,profile);
    const slots=[null],parts=new Set();
    let faceId=-1;
    for(const layer of layers){
        if(layer.parent && !["head","world","face"].includes(layer.parent))
            throw RangeError("Unknown portrait parent");
        if(!layer.paint&&!layer.asset)throw TypeError("Layer needs an asset or paint");
        if((layer.kind==="eye"||layer.kind==="mouth")&&layer.parent!=="face")
            throw RangeError("Eyes and mouth must attach to the face");
        if(layer.kind==="skin"){
            if(faceId>=0||layer.pair||(layer.parent&&layer.parent!=="head")||layer.x||!(layer.z>0))
                throw RangeError("One centred skin layer in front of the hinge required");
            faceId=slots.length;
        }
        const parent=layer.parent==="world"?-1:layer.parent==="face"?faceId:0;
        if(layer.parent==="face"&&faceId<0)throw RangeError("Skin must precede its children");
        if(layer.asset)parts.add(layer.asset);
        if(layer.temple)parts.add(layer.temple.asset);
        const surface=layer.curve?createCylinder(...layer.curve):null;
        const eye=layer.kind==="eye"?createEye(face,layer.radius,layer.rise,layer.w):null;
        for(let s=layer.pair?-1:1;s<=1;s+=2){
            const slot={x:0,y:0,z:0,angle:0,swing:0,...layer,parent,s,surface,eye};
            slot.x*=s;
            if(layer.temple){
                slot.ear=slots.findIndex(p=>p&&p.name===layer.temple.anchor&&p.s===s);
                if(slot.ear<1)throw RangeError("Missing temple anchor");
            }
            slots.push(slot);
        }
    }
    if(faceId<0||slots.length>24)throw RangeError("Portrait needs skin and at most 24 bones");
    const {key,pose}=createRig(slots.length);
    const state={yaw:0,pitch:0,roll:0,swing:0};
    let sample=motion;
    function keys(k,t){
        sample(state,t);
        const sy=sin(state.yaw),cy=cos(state.yaw),sn=sin(state.pitch),cn=cos(state.pitch);
        key(k,0,-1,state.x,state.y,state.roll);
        for(let id=1;id<slots.length;id++){
            const p=slots[id],s=p.s;
            let x=p.x,y=p.y,z=p.z,a=s*p.angle+p.swing*state.swing;
            if(p.rotate)a+=p.rotate(state,t,s);
            if(p.lift)y+=p.lift(state,t,s);
            if(p.parent===0){
                y=y*cn+(x*sy-z*cy)*sn;
                x=x*cy+z*sy;
            }else if(p.parent===faceId){
                y*=cn;
                if(p.paint||p.surface){
                    const d=face.z(x);
                    y+=(x*sy-d*cy)*sn;
                    x=x*cy+d*sy;
                }
            }
            key(k,id,p.parent,x,y,a);
        }
    }
    function draw(t,m,blink,sequence=motion){
        sample=sequence;
        const rig=pose(t,keys);
        sample(state,t);
        const {yaw,pitch}=state;
        face.turn(yaw,pitch);
        skin.turn(yaw,pitch);
        // Row zero is the hinge. World coordinates start at column seven.
        for(let n=12+7;n<rig.length;n+=12){
            const p=slots[rig[n+4]];
            const x=rig[n],y=rig[n+1],a=atan2(rig[n+3],rig[n+2]);
            const {s,asset,w,h}=p;
            if(p.paint){
                faceFrame(x,y,a);
                p.paint(s,yaw,pitch,m,blink);
            }else if(p.kind==="skin"){
                skin.draw(asset,x,y,w,h,a,0,p.ay,p.z);
            }else if(p.eye){
                const aperture=p.openness?p.openness(state,s):1;
                if(aperture>0){
                    const open=(1-blink)*aperture;
                    if(blink>p.close)face.lid(x,y,a,p.x,p.lid);
                    else p.eye.draw(p.look?p.look(state,s):asset,x,y,s*w,h*open,a,p.x,yaw,pitch,open);
                }
                if(p.detail){
                    const d=face.z(p.x),u=p.x*(cos(yaw)-1)+d*sin(yaw);
                    const v=(p.x*sin(yaw)-d*cos(yaw))*sin(pitch);
                    faceFrame(x+u*cos(a)-v*sin(a),y+u*sin(a)+v*cos(a),a);
                    p.detail(state,s,blink);
                }
            }else if(p.kind==="mouth"){
                if(m===0&&p.rest){
                    faceFrame(x,y,a);
                    p.rest(state);
                }else face.draw(asset,x,y,w+min(p.widen,m),h+p.open*m,a,p.x,p.ay);
            }else if(p.surface){
                p.surface.turn(yaw,pitch);
                p.surface.draw(asset,x,y,s*w,h,a,0,p.ay);
            }else if(p.parent===faceId){
                face.draw(asset,x,y,s*w,h,a,p.x,p.ay);
            }else{
                if(p.temple)drawTemple(rig,p.ear,s,yaw,p.temple);
                const width=s*w*(p.perspective?1-p.x*sin(yaw)/p.perspective:1);
                if(p.neck)drawNeck(rig,x,y,p.neck,true);
                sprite(asset,x,y,width,h,a,p.ax,p.ay);
                if(p.neck)drawNeck(rig,x,y,p.neck,false);
            }
        }
    }
    return {parts:Array.from(parts),draw};
}

// Follow the ear's position but retain head roll, independent of ear tilt.
function drawTemple(rig,ear,s,yaw,p){
    const reveal=max(0,-s*sin(yaw));
    if(reveal<.01)return;
    const n=12*ear+7,a=rig[9],b=rig[10];
    const x=rig[n]+s*p.x*a-p.y*b,y=rig[n+1]+s*p.x*b+p.y*a;
    sprite(p.asset,x,y,s*min(p.w,p.rate*reveal),p.h,atan2(b,a));
}

// Bridge the head socket to the collar, with the outline behind the torso.
function drawNeck(rig,x,y,p,outline){
    const tx=offset+scale*rig[7],ty=scale*(rig[8]+p.y);
    const bx=offset+scale*(x+p.x),by=scale*y;
    c.strokeQuad(tx,ty,(tx+bx)*.5,(ty+by)*.5,bx,by,
        (outline?p.outer:p.inner)*scale,outline?p.ink:p.fill);
}
