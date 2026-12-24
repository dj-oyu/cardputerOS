// Spring River, Flower, Moon, Night. Time in seconds, in the 304 x 108 chat viewport.
// Geometry is keyed by stroke and lap, never by the number of frames delivered.
import {bg,cache,target,rect,line,dot,mixRGB} from "./draw.js";
const {sin,cos,floor,abs,min,max,atan2,sqrt}=Math;
const paper=0xf9f2df,ink=0x142033,blue=0x596e87,lapSeconds=1800;
const edges=[0,240,420,720,1020,1200,1380,1500,1620,1800];
function ease(t){t=min(1,max(0,t));return t*t*(3-2*t)}
function mix(x){
    x=Math.imul(x^(x>>>16),0x7feb352d);
    x=Math.imul(x^(x>>>15),0x846ca68b);
    return (x^(x>>>16))>>>0;
}

// A small wet brush footprint, mixed once per session. The centre and the
// broken outside bristles share water. No frame-sized JS pixel pass.
function brushTip(color,seed){
    const w=24,h=10,n=w*h;
    const tex=new Uint32Array(n+1),wet=new Float32Array(n),pigment=new Float32Array(n);
    const flux=new Float32Array(n);
    tex[0]=w+(h<<16);
    for(let i=0;i<n;i++){
        const a=1-((i%w-11.5)/12)**2-((floor(i/w)-4.5)/5)**2;
        wet[i]=max(0,a);
        pigment[i]=wet[i]*(mix(i+seed)%11<3?.08:1);
    }
    for(let step=0;step<5;step++){
        flux.fill(0);
        for(let i=w+1;i<n-w-1;i++){
            if(!wet[i]||i%w===0||i%w===w-1)continue;
            const f=pigment[i]*wet[i]*.12;
            flux[i]-=4*f;
            flux[i-1]+=f;flux[i+1]+=f;flux[i-w]+=f;flux[i+w]+=f;
        }
        for(let i=0;i<n;i++){pigment[i]+=flux[i];wet[i]*=.8}
    }
    for(let i=0;i<n;i++){
        const a=min(255,floor(340*pigment[i])),v=a/255;
        tex[i+1]=(a<<24)|((v*(color>>16))<<16)|((v*(color>>8&255))<<8)|(v*(color&255));
    }
    return tex.buffer;
}
export function createScroll(seed,offset){
    const black=brushTip(ink,seed),light=brushTip(paper,seed+51),wash=brushTip(blue,seed+94);
    let root=0,last=-1,height=0,epoch=-1;
    function rand(i){return mix(root^Math.imul(i,0x9e3779b1))/4294967296}
    function dab(tip,x,y,w,h,angle=0){bg.drawSprite(tip,x,y,w,h,angle)}
    function stroke(x,y,u,v,width,tip=black){
        const dx=u-x,dy=v-y;
        dab(tip,(x+u)*.5,(y+v)*.5,sqrt(dx*dx+dy*dy)+width*1.6,width*2.7,atan2(dy,dx));
    }
    function ripple(x,y,r){
        if(r<=0)return;
        for(let j=0;j<2;j++){
            const a=r*(1-.31*j);
            for(let i=0;i<16;i++){
                const t=i*.392699;
                if(rand(320+j*16+i)>.16)
                    stroke(x+a*cos(t),y+a*.15*sin(t),x+a*cos(t+.42),y+a*.15*sin(t+.42),.68);
            }
        }
    }
    function tree(x,time,size,key){
        let y=86+10*rand(key);
        const count=5+floor(3*rand(key+1));
        for(let i=0;i<count;i++){
            const id=key+2+i*30;
            const u=x+size*(13+13*rand(id)),v=y+size*(26*rand(id+1)-21);
            stroke(x,y,u,v,1+(count-i)*.95);
            stroke(x,y-1,u,v-1,.8,wash);
            let a=u,b=v;
            for(let j=0;j<3;j++){
                const k=id+3+j*7;
                const p=a+size*(4+15*rand(k)),q=b+size*(rand(k+1)*12-(i%2?15:7));
                stroke(a,b,p,q,2.8-.8*j);
                const drift=4*sin(time*.93+i+j)+6*rand(k+3);
                stroke(p,q,p+drift,q+size*(9+rand(k+2)*16),.84);
                for(let l=0;l<3;l++){
                    const e=p+drift*l/3,h=q+size*l*5;
                    stroke(e,h,e+size*(l===1?-6:5),h+size*(5+8*rand(k+4+l)),1.48);
                }
                a=p;b=q;
            }
            x=u;y=v;
        }
    }
    function river(x,y,a,len,depth,id){
        for(let i=0;i<7;i++){
            a+=.93*(rand(id*13+i)-.5);
            const u=x+len*cos(a),v=y+len*sin(a);
            stroke(x,y,u,v,.4+depth*.92);
            if(depth>0&&(i===1||i===4))river(u,v,a+(i===1?1:-1)*(.43+rand(id+i)),len*.47,depth-1,id*7+i);
            x=u;y=v;
        }
    }
    function sky(top,bottom,h){
        for(let y=0;y<h;y+=2)rect(0,y,304,2,mixRGB(top,bottom,y/h));
    }
    function moon(x,y,r,color){
        dab(color===paper?light:wash,x,y,r*3.6,r*3.6);
        dot(x,y,r,color);
    }
    function water(x,t,level,shade){
        rect(0,level,304,108-level,shade);
        for(let i=0;i<92;i++){
            const h=rand(i+500),u=304*rand(i+600)+6*sin(t*.42+i);
            dab(i%4?wash:light,u,level+h*(108-level),10+rand(i+400)*72,1+h*2);
        }
        for(let i=0;i<21;i++)
            dab(light,x+8*sin(t*.74+i*5),level+2*i,7+36*rand(i+700),2);
    }
    function boat(x,y,w){
        const h=w*(1.26+.68*rand(804)),s=rand(805)<.5?-1:1;
        stroke(x-w,y-3,x,y,w*.18);
        stroke(x,y,x+w,y-4,w*.16);
        stroke(x,y,x,y-h,1.2);
        for(let j=1;j<=14;j++){
            const u=j/16,a=y-h+h*u;
            stroke(x,a,x+s*w*(.67*sin(u*2.5)+u*.15),a+1,h*.073);
        }
        for(let j=0;j<6;j++)dab(wash,x+4*sin(j),y+4+j*2,w*(1.5-j*.15),1.8);
    }
    // Sample a rotating velocity field analytically, so seeking does not
    // integrate all the elapsed frames. The profile only emerges briefly.
    function current(x,y,t,phase){
        const reveal=ease((phase-70)/45)*(1-ease((phase-135)/30));
        const settle=ease((phase-233)/57);
        for(let i=0;i<680;i++){
            const a=rand(1100+i)*6.283+t*(.02+.032*rand(i+3000));
            const r=10+rand(2000+i)*178;
            let u=x+r*cos(a+.019*r),v=y+.44*r*sin(a+.019*r)+8*sin(.063*u+a);
            if(i%3===0&&reveal>0){
                const h=rand(4000+i),p=(h-.51)*12;
                u+=reveal*(x+22*sin(3*h)+13/(1+p*p*5)-15*h+8*rand(5000+i)-u);
                v+=reveal*(h*108-v);
            }
            v+=settle*(68+sin(u*.07+t*.2)*4+rand(6000+i)*16-v);
            rect(u,v,i%4?1:2,1,i%3?0xc6d3d9:paper);
        }
    }
    function paint(scene,s,t,lap){
        // Keep the moon visible between the speech bubble and the fox.
        const x=122+rand(7)*39,y=31+rand(8)*16,r=12+rand(9)*10;
        const level=61+rand(10)*11;
        bg.clear(paper);
        if(scene===0){
            if(s<90){
                const d=ease(s/90);
                dab(black,x,55,9+470*d,9+57*d);
                for(let i=0;i<41;i++){
                    const a=i*.153+rand(800)*2;
                    stroke(x,55,x+cos(a)*d*(60+rand(i+42)*115),55+sin(a)*d*(19+rand(i+93)*18),.8+d*4);
                }
            }else{
                sky(mixRGB(paper,blue,ease((s-90)/50)),paper,level);
                moon(x,level+r-(level+r-y)*ease((s-108)/122),r,paper);
                water(x,t,level,0xd2d4ce);
            }
        }else if(scene===1){
            const fade=ease((s-86)/74);
            if(s>=160)return;
            sky(mixRGB(blue,paper,fade),paper,level);
            moon(x,y,r,paper);
            water(x,t,level,mixRGB(0xb8c4ce,paper,fade));
            tree(-9-s*.28,t,1,101);
            for(let i=0;i<64+fade*180;i++){
                const v=(rand(905+i)*108+t*(1+rand(1020+i)*3))%108;
                dab(light,rand(804+i)*304+6*sin(t*.39+i),v,7+fade*54,4+fade*28,i);
            }
            if(fade>.3)for(let i=0;i<25;i++)dab(light,rand(i+20)*304,rand(i+100)*108,210*fade,120*fade);
        }else if(scene===2){
            const dark=ease((s-27)/133),zoom=ease((s-182)/110);
            const a=r+zoom*180;
            bg.clear(mixRGB(paper,ink,dark));
            dot(x,y,a+1,mixRGB(paper,mixRGB(0xc4c1b6,blue,dark),ease(s/26)));
            dot(x,y,a,mixRGB(paper,0x354962,zoom));
            if(zoom>.12)current(x,y,t,0);
        }else if(scene===3){
            const d=ease((s-29)/43);
            sky(ink,mixRGB(paper,0x22334b,d),108);
            if(s<72){
                moon(x,y,r,paper);
                for(let i=0;i<1+floor(3*d);i++)
                    tree(-30+i*57,t,.55+.74*sin(.33*t+i)**2,120+i*239);
            }
            if(s>55)current(x,y,t,s);
            if(s>260)water(x,t,86,blue);
        }else if(scene===4||scene===5){
            const a=scene===4?s:s+180;
            const dark=ease((a-195)/78);
            sky(mixRGB(blue,ink,dark),mixRGB(paper,ink,dark),level);
            moon(x,y,r,paper);
            water(x,t,level,mixRGB(0xb7c5d0,ink,dark));
            for(let i=0;i<8;i++)dab(light,(a*1.4+rand(301)*220)%440-64+rand(i)*31,14+rand(i+24)*6,64,7);
            if(a<231)boat(182+rand(20)*42-a*.89,level+11+rand(902)*10,4+19*ease(a/119));
            if(a>137&&a<242){
                const p=rand(901)*35;
                for(let j=0;j<5;j++){
                    const u=p+68*j;
                    stroke(u,-6,u,113,4);
                    for(let k=0;k<20-16*ease((a-181)/43);k++)
                        stroke(u,k*3,u+68,k*3+2*sin(k*.3+t),.78);
                }
            }
            if(a>=225){
                const fade=ease((a-242)/91);
                dot(x,y+9,31,ink);
                moon(x,y+9,r*(1-fade)+2,paper);
                for(let i=0;i<34*fade;i++)
                    stroke(x-60,y+rand(600+i)*90-25,x+60,y+rand(800+i)*90-55,9);
                if(a>325)dot(x,y,2,paper);
            }
        }else if(scene===6){
            if(s>=40&&s<86){
                river(x,y,.3,29,3,70);
                river(x,y,3.35,29,3,270);
            }else{
                sky(ink,blue,level);
                moon(x,y,r,paper);
                water(x,t,level,0x60748d);
                if(s<21)ripple(x,level+20,s*1.9);
                if(s>=17&&s<40){
                    for(let i=0;i<3+floor(4*rand(84));i++){
                        const u=(s-17)*19-64-i*18,v=y+9*sin(u*.023+rand(11)*4)+rand(i+91)*17;
                        const f=t*9+rand(i+22)*6;
                        for(let side=-1;side<=1;side+=2){
                            const b=v-4+4*sin(f);
                            stroke(u,v,u+side*5,b,1.45);
                            stroke(u+side*5,b,u+side*12,b+4*sin(f-.85),1.04);
                        }
                    }
                }
                if(s>=86){
                    const q=(s-86)%11;
                    if(q<1.5){
                        const u=x+q*24,v=level+10-27*sin(q*2.094);
                        dab(black,u,v,21,9,q*2-1.5);
                    }else ripple(x+36,level+10,(q-1.5)*5);
                }
            }
        }else if(scene===7){
            sky(0x495673,paper,level);
            moon(x,y,r,mixRGB(ink,paper,ease(s/94)));
            water(x,t,level,0xc4c9d0);
            if(s<46)ripple(x,level+19,48-s);
            if(s>41&&s<111)tree(-9,t,1-ease((s-78)/33),101);
            for(let i=0;i<36;i++){
                const v=(rand(914+i)*108+540-s*(1+rand(i+21)*3))%108;
                dab(i%3?light:black,rand(209+i)*304+7*sin(t+i),v,8,4,t*.4+i);
            }
        }else{
            const fade=ease((s-57)/45);
            sky(mixRGB(blue,paper,fade),paper,108);
            if(s<54)moon(x,57+s*.54,r,paper);
            if(s<102)tree(-s*.72,t,1+s*.018,201);
            if(s>86&&s<161)stroke(x-114,0,x,33,6);
            if(s>=95){
                const fall=ease((s-151)/27);
                // Hand the last drop to the next lap at its own seed's origin.
                const nextX=122+mix(mix(seed+lap+1)^Math.imul(7,0x9e3779b1))/4294967296*39;
                const u=x+(nextX-x)*fall,v=42+13*fall;
                if(fall<1){
                    dot(u,v,9-6*fall,blue);dot(u,v,7-6*fall,paper);
                }
                dab(black,u-3*(1-fall),v-3*(1-fall),4+5*fall,4+5*fall);
            }
        }
    }
    return function render(ctx,seconds){
        if(epoch<0)epoch=seconds;
        const time=offset+max(0,seconds-epoch),lap=floor(time/lapSeconds);
        const t=time-lap*lapSeconds;
        let scene=0;
        while(t>=edges[scene+1])scene++;
        const rate=scene===6?12:4;
        const tick=floor(time*rate)*(12/rate);
        if(last!==tick||height!==ctx.height){
            root=mix(seed+lap);
            target(bg);
            const sample=tick/12-lap*lapSeconds;
            paint(scene,sample-edges[scene],sample,lap);
            target(ctx);
            height=ctx.height;last=tick;
        }
        ctx.drawImage(cache,0,0,0,0,ctx.width,ctx.height);
    };
}
