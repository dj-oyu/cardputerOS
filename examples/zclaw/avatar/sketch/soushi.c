// 相思 | Longing. TinyGL C sketch, PR #17 (588c8fb).
// START is seconds into chapter 6. Enter restarts, Up changes the seed.
// Top-left logical coordinates, 304 x 108. Offscreen targets have 8/10 px margins.
#define START 0
#define SEED 76452u
#define RATE 1
static const char *voyageSrc = R"(
uniform vec4 moon,cue,boat,sail;
float hash(vec2 p){
 vec3 q=fract(vec3(p.xyx)*vec3(.1031,.1137,.1379));
 q+=dot(q,q.yzx+19.19);
 return fract((q.x+q.y)*q.z);
}
float valueNoise(vec2 p){
 vec2 i=floor(p),f=fract(p);f=f*f*(3.-2.*f);
 return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+1.),f.x),f.y);
}
float fb(vec2 p){
 mat2 rot=mat2(1.6,1.2,-1.2,1.6);
 return .55*valueNoise(p)+.27*valueNoise(rot*p)+.13*valueNoise(rot*rot*p)+.05*valueNoise(8.*p);
}
float circle(float d,float r,float feather){return 1.-smoothstep(r-feather,r+feather,d);}

void main(){
 vec2 p=gl_FragCoord.xy-vec2(8.,10.);
 float t=cue.x,h=p.y-moon.w;
 float wash=fb(p*.031+vec2(cue.z+t*.006,0));
 float row=valueNoise(vec2(p.y*1.28,t*.23));
 float wave=fb(vec2(.086*p.x+t*.19,p.y*1.4+row*2.+cue.z));
 float glint=circle(abs(p.x-moon.x+14.*(wave-.5)+10.*(row-.5)),moon.z*.68+max(0.,h)*.14,10.);
 float water=(.035+.61*wave*wave+.18*row)*(1.-glint*smoothstep(.16,.52,wave));
 float edge=length(p-moon.xy)-moon.z;
 float sky=(.16+.65*pow(clamp(1.-p.y/moon.w,0.,1.),1.55)+.85*(wash-.33))*(1.+smoothstep(0.,60.,t));
 sky*=1.-.58*exp(-abs(edge)*.066);
 float d=mix(sky*smoothstep(-.5,.5,edge),water,smoothstep(-1.,2.,h+wave*1.4));
 vec2 b=(p-boat.xy)/1.3;
 float u=clamp((b.y+boat.z)/(boat.z-6.),0.,1.);
 float x=b.x-mix(boat.w,2.,u);
 float cloth=step(-boat.z,b.y)*step(b.y,-6.)*step(0.,x*sail.x)*step(x*sail.x,11.*sin(2.1*u)+2.*u+sin(.52*t+.4*u)*u);
 float mast=circle(abs(x),.55,.33)*step(-boat.z-3.,b.y)*step(b.y,-1.);
 float hull=circle(abs(b.x),20.,1.)*circle(abs(b.y+1.+.006*b.x*b.x),1.8,.6);
 float cabin=circle(length((b+vec2(7.,5.))*vec2(.39,1.)),3.,.6);
 d+=1.84*max(max(hull,cabin),max(cloth,mast));
 float off=106.-6.*t;
 float post=abs(mod(p.x-off+38.5,77.)-38.5);
 float bar=min(abs(p.y-4.),min(abs(p.y-86.),abs(p.y-96.)));
 float slat=p.y+max(0.,t-10.)-sin(off+t);
 float shade=step(off-1.,p.x)*step(p.x,off+309.)*max(circle(min(post,bar),1.6,.63),step(slat,42.)*(.27+.41*abs(sin(slat*2.06))));
 d+=1.98*shade+.10*hash(floor(p*.85));
 gl_FragColor=vec4(mix(vec3(.042,.084,.129),vec3(.988,.964,.894),exp(-max(0.,d)*vec3(1.57,1.38,1.15))),1.);
}
)";

static const char *brushSrc = R"(
uniform vec4 moon, cue;
float grain(vec2 p){
 vec3 q=fract(vec3(p.xyx)*vec3(.1031,.1137,.1379));
 q+=dot(q,q.yzx+19.19);
 return fract((q.x+q.y)*q.z);
}
float band(float d,float w){return 1.-smoothstep(w-.44,w+.51,abs(d));}
void main(){
 vec2 q=gl_FragCoord.xy-vec2(160.,64.);
 float a=atan(q.y,q.x),r=length(q);
 float f=fract((-2.15-cue.y-a)/6.2831853)*1.06135;
 float radius=31.+1.32*sin(3.*a+cue.y)+.75*cos(a*4.)+2.7*pow(f,8.);
 float width=1.6+4.75*pow(abs(sin(3.14159*(f+.12))),2.)+.8*cos(7.*f);
 float tooth=grain(floor(q)+cue.z);
 float lane=(r-radius+.25*tooth)/width;
 // Project a fan of 17 tufts onto the normal; a dry tuft skips the paper.
 float tuft=floor(lane*8.+.5);
 float charge=.35+.65*grain(vec2(tuft,cue.z))+.11*sin(32.*f+tuft*.25)-f*.98;
 float arc=band(r-radius,width)*smoothstep(-.11,.19,charge+.19*(tooth-.5))*(1.-smoothstep(.88,1.,f));
 float gap=sin((r+.65*sin(a*4.)-31.)*3.55+1.12*sin(a*2.)+.46*tooth);
 arc=max(arc,.56*band(r-radius,width*.88)*(1.-smoothstep(.73,.97,f)));
 arc*=1.-smoothstep(.24,.41,f)*smoothstep(.35,.94,gap+.34*tooth)*(.63+.28*tooth);
 arc=max(arc,.66*band(r-37.5,.58)*(1.-smoothstep(.25,.32,f)));
 float finish=clamp((-a-.29)/2.27,0.,1.);
 float hair=band(r-30.,.36+1.11*sin(3.14159*finish))*step(-2.56,a)*step(a,-.29)*(.52+.48*tooth);
 float arrival=mix(27.+10.*(acos(clamp(1.-2.*f,-1.,1.))/3.14159),34.8+2.9*finish,step(arc,hair));
 arc=max(arc,hair);
 float g=0.,y=clamp((q.y-16.)/19.,0.,1.);
 if(q.y>16.&&q.y<36.){
   g=max(band(q.x+31.-24.*y*y,3.9-2.*y),band(q.x-19.-10.*cos(1.55*y),2.+y));
   if(arc<g)arrival=(q.x<0.?36.6:38.)+y*2.;
 }
 float u=(q.x+46.)/104.;
 if(u>0.&&u<1.){
   float foot=band(q.y-37.-1.16*sin(6.*u)+2.5*u,3.26-1.83*u)*(1.-smoothstep(.52,1.,u)*(.28+.72*tooth));
   if(foot>max(g,arc))arrival=40.+3.1*u;
   g=max(g,foot);
 }
 float wash=0.;
 for(int i=0;i<5;i++){
   float j=float(i),v=(q.x+82.-j*8.)/160.;
   float dy=q.y-43.-grain(vec2(j,cue.w))*16.-1.8*sin(4.*v+j)-2.*v;
   wash+=.32*band(dy,3.1)*smoothstep(0.,.13,v)*(1.-smoothstep(.42,.95,v));
 }
 gl_FragColor=vec4(arc,g,wash,(arrival-23.)/22.);
}
)";

static const char *fieldSrc = R"(
uniform vec4 moon, cue;
float hash(vec2 p){
 vec3 q=fract(vec3(p.xyx)*vec3(.1031,.1137,.1379));
 q+=dot(q,q.yzx+19.19);
 return fract((q.x+q.y)*q.z);
}
float valueNoise(vec2 p){
 vec2 i=floor(p),f=fract(p);f=f*f*(3.-2.*f);
 return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+1.),f.x),f.y);
}
float fb(vec2 p){
 mat2 rot=mat2(1.6,1.2,-1.2,1.6);
 return .55*valueNoise(p)+.27*valueNoise(rot*p)+.13*valueNoise(rot*rot*p)+.05*valueNoise(8.*p);
}
float circle(float d,float r,float feather){return 1.-smoothstep(r-feather,r+feather,d);}

void main(){
 vec2 p=gl_FragCoord.xy-vec2(8.,10.);
 float key=fb(p*.033+cue.z);
 float bloom=fb(p*vec2(.019,.046)+vec2(3.*key,cue.w));
 gl_FragColor=vec4(key,bloom,valueNoise(vec2(p.x*.054,p.y*2.2)),valueNoise(p*1.9));
}
)";

static const char *wetSrc = R"(
uniform sampler2D paper,brush;
uniform float time,reset;
void main(){
 ivec2 p=ivec2(gl_FragCoord.xy);
 vec4 c=texelFetch(paper,p,0),b=texelFetch(brush,p,0);
 vec4 avg=.25*(texelFetch(paper,p+ivec2(1,0),0)+texelFetch(paper,p-ivec2(1,0),0)+texelFetch(paper,p+ivec2(0,1),0)+texelFetch(paper,p-ivec2(0,1),0));
 if(reset>.5){c=vec4(0.);avg=vec4(0.);}
 float ink=max(b.r,b.g)*smoothstep(0.,.21,time-23.-b.a*22.);
 float fresh=max(0.,ink-c.a);
 float fibre=.56+.41*fract(dot(vec2(p),vec2(.3762,.6637)));
 float water=min(1.,mix(c.g,avg.g,.87*fibre)*.975+fresh*.68*2.);
 float mobile=mix(c.r,avg.r,.78*fibre*water);
 float edge=mix(c.b,avg.b,.29*water)+mobile*.047;
 gl_FragColor=vec4(mobile*.93+fresh,water,edge,ink);
}
)";

static const char *roomSrc = R"(
uniform sampler2D wings,brushPaper,fieldTex,previous;
uniform vec4 moon, cue;
float hash(vec2 p){
 vec3 q=fract(vec3(p.xyx)*vec3(.1031,.1137,.1379));
 q+=dot(q,q.yzx+19.19);
 return fract((q.x+q.y)*q.z);
}
float valueNoise(vec2 p){
 vec2 i=floor(p),f=fract(p);f=f*f*(3.-2.*f);
 return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+1.),f.x),f.y);
}
float fb(vec2 p){
 mat2 rot=mat2(1.6,1.2,-1.2,1.6);
 return .55*valueNoise(p)+.27*valueNoise(rot*p)+.13*valueNoise(rot*rot*p)+.05*valueNoise(8.*p);
}
float circle(float d,float r,float feather){return 1.-smoothstep(r-feather,r+feather,d);}
float strokeD(vec2 p,vec2 a,vec2 b){
 vec2 v=b-a;
 return length(p-a-v*clamp(dot(p-a,v)/dot(v,v),0.,1.));
}
vec3 bronze(vec2 p,vec3 under,float t,float grain,float tooth){
 float open=smoothstep(19.,28.,t);
 float dark=smoothstep(128.,159.,t);
 float end=smoothstep(147.,174.,t);
 vec2 ctr=mix(moon.xy,vec2(moon.x,44.),open);
 vec2 q=p-ctr;
 float rock=smoothstep(43.,58.,t)-.38*smoothstep(58.,67.,t)+.56*smoothstep(76.,96.,t)-1.18*smoothstep(99.,126.,t);
 float pitch=rock*.247+.015*sin(.71*t)*rock;
 float yaw=.105*sin((t-43.)*.093)*rock;
 vec2 n=q/vec2(cos(yaw),cos(pitch));
 float r=length(n)+.36*(tooth-.5);
 vec4 field=texture2D(fieldTex,(p+vec2(8.,10.))/vec2(320.,128.));
 float key=field.r;
 vec3 ink=vec3(.027,.055,.083),paper=vec3(.988,.964,.894);
 vec2 paperUV=(q+vec2(160.,64.))/vec2(320.,128.);
 vec2 rimUV=(n+vec2(160.,64.))/vec2(320.,128.);
 vec4 baseMask=texture2D(wings,paperUV);
 vec4 arcMask=texture2D(wings,rimUV);
 vec2 base=baseMask.gb*vec2(smoothstep(0.,.21,t-23.-22.*baseMask.a),smoothstep(24.,30.,t));
 float arc=arcMask.r*smoothstep(0.,.21,t-23.-22.*arcMask.a);
 vec3 stain=texture2D(brushPaper,paperUV).rgb;
 // Let untouched paper separate the hanging wash from the table.
 float bloom=field.g;
 float haze=smoothstep(.12,.83,bloom)*smoothstep(-28.,146.,q.x+39.-.79*q.y);
 float plane=smoothstep(32.,46.,q.y+4.*key);
 float grainWood=field.b;
 float density=.014+haze*.24+.62*base.y+.16*plane*key;
 density+=exp(-length((q-vec2(0.,43.))/vec2(61.,8.)))*(.69+.4*grainWood);
 // Trace the lunar beam back from each point on the table to the round
 // aperture. Positive y is down, positive z points towards the viewer.
 vec3 normal=normalize(vec3(sin(yaw)*cos(pitch),sin(pitch),cos(yaw)*cos(pitch)));
 vec3 incident=normalize(vec3(-.13,.145,-1.));
 vec3 ray=reflect(incident,normal);
 float depth=(q.y-37.)/.215;
 vec3 onTable=vec3(q.x,37.,depth);
 float dist=dot(onTable,normal)/max(.01,dot(ray,normal));
 vec3 aperture=onTable-dist*ray;
 float falloff=length(aperture);
 float soft=3.6+.041*max(0.,dist)+4.*.68;
 float edge=falloff+4.7*(grainWood-.5)+1.65*(tooth-.5)+6.*(key-.5);
 float spot=1.-smoothstep(28.-soft,28.+soft,edge);
 float lightPath=smoothstep(1.,10.,depth)*smoothstep(.05,.32,ray.y);
 float feather=exp(-abs(edge-27.)/soft);
 float reflectedLux=lightPath*max(0.,ray.y)*(.83+.23*grainWood+.13*key);
 density*=1.-(.91+.09*grainWood)*smoothstep(.01,.68,reflectedLux*(spot+.12*feather));
 vec3 room=mix(ink,paper,exp(-density*vec3(1.68,1.28,1.01)));
 // The same moon slides up out of the glass as the horizon rises into view.
 vec2 view=n+vec2(64.*sin(2.*yaw),76.*sin(2.*pitch));
 float horizon=view.y-34.;
 float cloud=fb(view*.077+vec2(t*.024,cue.z));
 float sun=length(view)-mix(mix(moon.z,12.,open),1.55,end)+.46*(tooth-.5);
 float sky=(.26+1.95*cloud*cloud+.48*key)*(1.-.74*exp(-abs(sun)*.23));
 vec3 reflected=mix(ink,paper,exp(-sky*vec3(1.84,1.48,1.16)));
 reflected=mix(reflected,paper,circle(sun,0.,.56));
 float ripple=fb(vec2(view.x*.17+t*.34,view.y*1.2));
 float path=exp(-abs(view.x+(ripple-.5)*12.)*.12);
 vec3 river=mix(ink,paper,clamp(.11+.57*ripple+path*smoothstep(.31,.68,ripple),0.,1.));
 reflected=mix(reflected,river,smoothstep(-.44,.5,horizon));
 // The little sail seen earlier, clipped at the edge of the glass.
 vec2 boat=vec2(view.x-(t-78.)*.62,horizon-3.-.39*sin(1.82*t));
 float hull=max(abs(boat.y)-1.,abs(boat.x)-7.-boat.y*1.5);
 float sail=max(max(boat.y+1.3,-boat.y-11.),max(-boat.x,boat.x-(boat.y+11.)*.54-.2));
 float mast=strokeD(boat,vec2(0.,0.),vec2(0.,-12.))-.49;
 reflected=mix(reflected,ink*.35,1.-smoothstep(-.2,.45,min(hull,min(sail,mast))));
 float sweep=n.x+.48*n.y+27.-rock*41.+yaw*63.;
 reflected=mix(reflected,paper,.33*exp(-abs(sweep+2.*key)*.23)*tooth);
 float form=smoothstep(27.,40.,t);
 float border=circle(r+2.8*(key-.5),27.,mix(17.,2.1,form));
 room=mix(room,reflected,border);
 float black=max(arc,base.x);
 room=mix(ink,room,exp(-vec3(1.25,.92,.57)*(stain.r*.58+.63*stain.b*1.33)));
 room=mix(room,ink,smoothstep(.01,.87,black)*(.91+.09*tooth));
 room=mix(room,ink,smoothstep(0.,1.,dark+(key-.5)*dark*(1.-dark)*2.)*(1.-circle(r,28.,.64)));
 room=mix(room,ink+paper*circle(length(q),1.55,.67),smoothstep(.86,1.,end));
 return mix(under,room+.049*(grain-.5)+.027*(tooth-.5),open);
}

void main(){
 vec2 p=gl_FragCoord.xy-vec2(8.,10.);
 float grain=hash(floor(p));
 float tooth=texture2D(fieldTex,gl_FragCoord.xy/vec2(320.,128.)).a;
 vec3 night=texture2D(previous,gl_FragCoord.xy/vec2(320.,128.)).rgb;
 gl_FragColor=vec4(bronze(p,night,cue.x,grain,tooth),1.);
}
)";

static const char *screenSrc = R"(
uniform sampler2D picture;
void mainImage(out vec4 color,in vec2 at){
 vec2 p=vec2(at.x,iResolution.y-at.y)-iResolution.xy*.5;
 color=texture2D(picture,(p+vec2(160.,64.))/vec2(320.,128.));
 if(abs(p.x)>152.||abs(p.y)>54.) color=vec4(.03,.05,.08,1.);
}
)";

int voyage, brushProgram, fieldProgram, diffuse, room, present;
int stamp, field, paper[2], picture, side;
unsigned seed=SEED;
float u[16], baseTime, lastTime, due;
unsigned scramble(unsigned x){
    x=(x^(x>>16))*0x7feb352du; x=(x^(x>>15))*0x846ca68bu;
    return x^(x>>16);
}
float pick(unsigned i){return (scramble(seed+i*0x9e3779b1u)>>8)/16777216.f;}
void initPaper(void){
    u[0]=103+pick(1)*69; u[1]=28+pick(2)*18; u[2]=14+pick(3)*10; u[3]=60+pick(4)*11;
    u[4]=0; u[5]=((seed*1664525u+1013904223u)>>8)*(.31f/16777216.f);
    u[6]=pick(5)*21; u[7]=pick(6)*34;
    tglPass(stamp,brushProgram,u,8);
    tglPass(field,fieldProgram,u,8);
    side=0; lastTime=-1;
}
void setup(void){
    voyage=tglFragmentShader(voyageSrc);
    brushProgram=tglFragmentShader(brushSrc);
    fieldProgram=tglFragmentShader(fieldSrc);
    diffuse=tglFragmentShader(wetSrc);
    room=tglFragmentShader(roomSrc);
    present=tglFragmentShader(screenSrc);
    stamp=tglTarget(320,128); field=tglTarget(320,128);
    paper[0]=tglTarget(320,128); paper[1]=tglTarget(320,128);
    picture=tglTarget(320,128);
    initPaper();
}
void draw(float t){
    if(tglKey(KEY_UP)){seed++;initPaper();}
    if(tglKey(KEY_ENTER)){baseTime=t;lastTime=-1;}
    float s=fmodf(START+(t-baseTime)*RATE,180.f);
    u[4]=s;
    int start=lastTime<0||s<lastTime;
    if(start)due=0;
    else due=fminf(due+tglDelta()*24,4);
    int steps=start?(s>27?5:1):(int)due;
    if(!start)due-=steps;
    if(start||(s>=24&&lastTime<57)){
        tglTexture(1,stamp,GL_NEAREST);
        for(int i=0;i<steps;i++){
            tglTexture(0,paper[side],GL_NEAREST);
            float update[2]={start?s:s-(steps-1-i)*RATE/24.f,(start&&i==0)?1.f:0.f};
            tglPass(paper[1-side],diffuse,update,2);
            side=1-side;
        }
    }
    lastTime=s;
    // After diffusion the other sheet is scratch space until the next frame.
    if(s<28){
        float a=180+s;
        u[8]=254+pick(12)*44-(1.02f+pick(13)*.49f)*a;
        u[9]=u[3]+11+pick(14)*17+1.1f*sinf(a*.74f);
        u[10]=(1.4f+pick(15)*.65f)*21; u[11]=pick(16)*6-3;
        u[12]=pick(17)>.5f?1:-1;
        tglPass(paper[1-side],voyage,u,16);
    }
    tglTexture(3,s<28?paper[1-side]:field,GL_NEAREST);
    tglTexture(0,stamp,GL_LINEAR);
    tglTexture(1,paper[side],GL_LINEAR);
    tglTexture(2,field,GL_NEAREST);
    tglPass(picture,room,u,8);
    tglTexture(0,picture,GL_NEAREST);
    tglShader(present,0,0);
}
