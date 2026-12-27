// Spring River, Flower, Moon, Night / Zhang Ruoxu. One TinyGL sketch.
// Set START to a second in [0,1800) and SEED to a nonzero word to replay.
// Left/right: neighbouring tableau. Up: new composition. Enter: hold.
#define START -1
#define SEED 0
#define RATE 1
#define CHAT 0  // 1 forces the chat framing in standalone previews
static int chat;
static const char *preamble = R"(
uniform vec4 cue;     // scene, local seconds, random phase, grain phase
uniform vec4 moon;    // centre xy, radius, water level
uniform vec4 form;    // motif anchor xy and extent
uniform vec4 wind;    // slope, bend, phase, breeze
uniform vec4 brush;   // pigment in the core, shoulder, edge and wet halo
float radial(vec2 p) {
    return length(p);
}
float hash(vec2 p) {
    vec3 q=fract(vec3(p.xyx)*vec3(.1031,.1137,.1379));
    q+=dot(q,q.yzx+19.19);
    return fract((q.x+q.y)*q.z);
}
float n(vec2 p) {
    vec2 i=floor(p), f=fract(p);
    f=f*f*(3.-2.*f);
    return mix(mix(hash(i),hash(i+vec2(1.,0.)),f.x),
               mix(hash(i+vec2(0.,1.)),hash(i+1.),f.x),f.y);
}
float disk(float d,float r,float feather) {
    return 1.-smoothstep(r-feather,r+feather,d);
}
float stroke(vec2 p,vec2 a,vec2 b,float width) {
    vec2 v=b-a;
    float s=clamp(dot(p-a,v)/max(dot(v,v),.001),0.,1.);
    float d=length(p-a-v*s);
    float f=d/(width*(1.-.62*s)+.55);
    vec4 weights=max(vec4(0.),1.-abs(f*2.-vec4(0.,1.,2.,3.)));
    return dot(weights,brush);
}
float river(vec2 p,float grain) {
    float t=cue.y+(cue.x==1.?240.:cue.x==8.?240.:cue.x==7.?120.:cue.x==4.||cue.x==5.?300.:0.);
    float h=p.y-moon.w;
    // Only the two-unit shore needs both sheets. Keep the original
    // smoothstep in that band, including its subpixel jitter.
    float sky=0.;
    if(h<1.){
        float d=radial(p-moon.xy);
        float mist=n(vec2(p.x*.024+t*.009,p.y*.065+cue.z));
        sky=(.63-p.y*.007+.42*mist)*(1.-disk(d,moon.z,.7+mist));
        sky*=.7+.58*n(vec2(p.x*.009+t*.004,p.y*.055+mist*.67)+cue.z);
    }
    if(h<=-1.)return max(0.,sky);
    float drift=sin(p.y*8.7+cue.w+t*.61);
    float light=disk(abs(p.x-moon.x+drift*9.),13.,11.);
    float ripple=n(vec2(p.x*.056+t*.27+cue.z,floor(p.y*.87)));
    float wave=n(vec2(p.x*.087+t*.19,p.y*1.37+ripple*1.8+cue.z));
    float water=(.06+.54*wave*wave+.18*ripple+.06*grain)*(1.-light*smoothstep(.17,.55,wave));
    water+=.073*sin(p.y*7.2+3.*wave+t*.59)*wave;
    return mix(max(0.,sky),water,smoothstep(-1.,1.,h));
}
float rings(vec2 p,float size) {
    float r=length(p*vec2(1.,5.));
    return (disk(abs(r-size),.84,1.)+.45*disk(abs(r-size*.73),.6,1.))
           *smoothstep(0.,5.,size)*(1.-smoothstep(19.,42.,size));
}
)";

static const char *dispatch = R"(
void mainImage(out vec4 color,in vec2 at) {
    vec2 p=at-vec2(8.,10.);

    if(cue.x!=5. && (abs(p.x-152.)>152.||abs(p.y-54.)>54.)){color=vec4(.03,.05,.08,1.);return;}
    float g=hash(floor(p)+cue.w);
    float tooth=n(p*.31+cue.z);
    float d=paint(p+vec2(g-.5,tooth-.5)*.86,g);
    float dry=smoothstep(.48,.95,tooth)*smoothstep(.4,.86,g)*smoothstep(.53,1.4,d);
    d=max(0.,d*(.93+.16*g-.59*dry));
    vec3 paper=vec3(.976,.95,.884);
    vec3 black=vec3(.051,.092,.163);
    vec3 c=mix(black,paper,exp2(-d*vec3(2.05,1.85,1.54)));
 )";
static const char *seam = R"(
    // End and beginning share a drop, including paper grain at the seed change.
    float clock=cue.x==8.?cue.y-180.:cue.y;
    if((cue.x==8.&&clock> -23.)||(cue.x==0.&&clock<20.)){
        float grain=hash(floor(p))-.5;
        vec2 z=p-vec2(moon.x,clock<0.?form.z:55.);
        z.x/=1.+.059*max(0.,clock);
        float radius=clock<0.?form.w:3.+.26*clock;
        float liquid=smoothstep(-8.,16.,clock);
        float edge=disk(length(z)+.42*grain,radius,.55+liquid);
        float core=disk(length(z+vec2(.6,1.)),radius-1.6,.6)*smoothstep(3.,6.,radius)*(1.-smoothstep(-14.,-3.,clock));
        float amount=smoothstep(-23.,-3.,clock)*(1.-smoothstep(1.,20.,clock));
        c=mix(c,mix(paper,black,edge*(1.-core)*(.96-.26*liquid)),amount);
        g=mix(g,grain+.5,amount);
    }
 )";
static const char *finish = R"(
    color=vec4(c+(g-.5)*.042,1.);
}
)";

// 1. One wet dot spreads until its edge becomes a tidal front.
static const char *tide = R"(
float tideInk(vec2 p,float water) {
    float t=cue.y;
    vec2 q=p-vec2(moon.x,55.);
    float f=smoothstep(0.,110.,t);
    float vein=n(q*.088+cue.z)+.47*n(q*.27+cue.w);
    float d=radial(q*vec2(1./(1.+7.*f),1.));
    float rad=2.1+f*(20.+11.*vein);
    float pool=disk(d,rad,1.+4.*f)*(.71+vein)*1.3;
    return mix(pool,water,smoothstep(65.,124.,t));
}
)";

// 2, 8, 9. The same seeded bough returns in memory, with new growth.
static const char *willow = R"(
float paint(vec2 p,float g) {
    float t=cue.y;
    bool dream=cue.x==7.;
    bool end=cue.x==8.;
    // The first bough drifts into focus from above, the late one grows from the left.
    float focus=smoothstep(10.,33.,t);
    vec2 b=p-form.xy;
    if(cue.x==1.){
        b=vec2(304.-p.x-form.x,p.y-12.-23.*focus);
        b.y-=.046*b.x+4.*(1.-focus)*(g-.5);
    }
    float u=b.x;
    float base=wind.x*u+wind.y*sin(.037*u+cue.z);
    float bark=abs(b.y-base+1.6*sin(u*.11+cue.w));
    float limb=disk(bark,max(0.,5.-u*.035),1.1)*disk(u,136.,4.);
    float sticks=0.;
    for(int i=0;i<6;i++){
        float h=fract(float(i)*.613+wind.z);
        float x=6.+float(i)*21.+h*15.+5.*sin(cue.w+float(i)*3.);
        float y=wind.x*x+wind.y*sin(.037*x+cue.z)-1.6*sin(x*.11+cue.w);
        float side=sign(h-.46);
        vec2 a=vec2(x,y),c=a+vec2(12.+h*19.,side*(8.+h*15.));
        vec2 joint=mix(a,c,.52)+vec2(1.,5.*sin(28.*h+cue.z));
        float leaf=max(stroke(b,a,joint,1.73),stroke(b,joint,c,1.17));
        vec2 spur=joint+vec2(5.+12.*h,side*(6.+8.*h));
        leaf=max(leaf,stroke(b,joint,spur,.66));
        float bloom=disk(length(b-spur),1.8+1.4*g,.67);
        leaf+=.78*bloom*(1.-.63*g);
        vec2 v=b-c;
        v.x-=v.y*(h*.46-.21+.088*sin(wind.w+h*6.));
        float twig=disk(abs(v.x),.57,.73);
        float tips=disk(abs(v.x-sign(sin(v.y*.5))*mod(v.y,6.)*.86),1.13,.78);
        leaf+=max(twig,tips)*smoothstep(-1.,1.,v.y)*disk(v.y,15.+h*14.,2.);
        sticks=max(sticks,leaf);
    }
    float show=dream?smoothstep(30.,60.,t):1.;
    if(cue.x==1.)show=smoothstep(0.,16.,t)*(.18+.82*focus)*(1.-smoothstep(7.*t-18.,7.*t,b.x));
    float d=river(p,g)+show*max(limb,sticks)*1.58;
    if(end){
        vec2 drop=p-vec2(moon.x,form.z);
        float dew=1.42*disk(radial(drop),form.w,1.);
        dew*=1.-disk(radial(drop+vec2(1.,2.)),max(0.,form.w-2.),.74)*smoothstep(3.,6.,form.w);
        float tip=stroke(p,vec2(moon.x-139.,4.),vec2(moon.x,form.z-6.),7.);
        return mix(d,dew+tip*(1.-smoothstep(130.,155.,t)),smoothstep(56.,110.,t));
    }
    vec2 v=p+vec2(7.*sin(.066*p.y+wind.w),t*(dream?3.:-2.)+4.*sin(p.x*.16+cue.z));
    vec2 id=floor(v/16.);
    float flake=hash(id+cue.w);
    vec2 petal=mod(v,16.)-vec2(2.+12.*flake,2.+12.*hash(id.yx+cue.z));
    float dust=disk(length(petal*vec2(.84,1.29)),.72+1.47*flake,.72)*smoothstep(.15,.59,flake);
    if(dream){
        d+=rings(p-vec2(moon.x,83.),42.-t)*.8;
        d+=disk(radial(p-moon.xy),moon.z,.86)*smoothstep(0.,8.,t)*(1.-smoothstep(8.,76.,t))*2.;
        return d+.7*dust*smoothstep(0.,7.,t)*(1.-smoothstep(94.,120.,t));
    }
    float white=smoothstep(65.,160.,t);
    // A falling petal touches the reflected moon and breaks its edge.
    float touch=t-68.;
    vec2 drop=p-moon.xy;
    float ring=rings(drop,max(0.,touch)*4.);
    d+=.43*ring;
    d+=.81*disk(length((drop+vec2(4.*sin(t*.33),max(0.,-touch)*3.))*vec2(.62,1.)),1.2,.6)*smoothstep(48.,59.,t)*(1.-smoothstep(68.,75.,t));
    return mix(d,.015,dust*smoothstep(0.,32.,t))*(1.-white);
}
)";

// 3, 4. Invert paper and moon. Carry the particles into the reflection.
static const char *infinite = R"(
float paint(vec2 p,float g) {
    // The isolated moon has no river. Keep this uniform branch simple.
    float stream=0.;
    if(cue.x!=2.)stream=river(p,g);
    if(cue.x==0.)return tideInk(p,stream);
    float t=cue.y;
    vec2 q=p-moon.xy;
    float r=radial(q);
    float v=n(p*.044+cue.z);
    float lunar=disk(r+2.*v,moon.z,1.2);
    float rim=disk(abs(r+v-moon.z),.44,.76);
    float time=cue.x==2.?t-300.:t;
    float turn=time*.061+length(p-form.xy)*.04+v;
    vec2 field=p+vec2(sin(turn),cos(turn))*16.;
    float cloud=n(field*.048+cue.z);
    float stars=smoothstep(.80,1.,g+.32*cloud-.12);
    float dark=1.7+v*.4;
    if(cue.x==2.){
        float back=smoothstep(20.,160.,t);
        float inside=smoothstep(148.,282.,t);
        float halo=exp(-abs(r-moon.z)*.095);
        float ground=dark*back*(1.-lunar*(1.-inside))*(1.-.33*halo*(1.-inside));
        ground+=inside*(1.-inside)*lunar*(.43+v);
        return (ground+rim*.24*smoothstep(0.,68.,t))*(1.-stars*inside);
    }
    float h=(p.y-54.)*.12;
    float profile=form.x+19.*sin(.033*p.y)+12./(1.+h*h*5.)-.11*p.y
        +3.*exp(-abs(p.y-59.)*.45)+4.*exp(-abs(p.y-64.)*.5)
        +6.*exp(-abs(p.y-69.)*.21)-6.*smoothstep(76.,83.,p.y);
    float memory=smoothstep(68.,113.,t)*(1.-smoothstep(140.,172.,t));
    float face=disk(abs(p.x-profile),3.,6.)*memory;
    float dust=smoothstep(.81,1.08,g+.67*face+.39*cloud-.15);
    float settle=smoothstep(204.,287.,t);
    float belt=disk(abs(p.y-72.+6.*sin(p.x*.05+turn)),9.,12.);
    float space=dark*(1.-mix(stars,dust,smoothstep(0.,18.,t)));
    float water=stream*(1.-dust*belt);
    float generations=stream;
    float px=p.x+cue.z+v*12.;
    float limb=mod(px,46.)-23.;
    float life=fract(.035*t+floor(px/46.)*.31);
    float height=moon.w-p.y;
    float tree=disk(abs(limb),1.5,.98)+disk(abs(abs(limb)+mod(height,8.)-9.),1.,1.1);
    generations+=tree*disk(height,34.*sin(life*3.14),4.)*smoothstep(-2.,3.,height);
    return mix(mix(space,generations,smoothstep(0.,22.,t)*(1.-smoothstep(26.,54.,t))),water,settle);
}
)";

// 5, 6. A sail, the blind and the mirror. Dry strokes gradually bury the light.
static const char *crossing = R"(
float ferry(vec2 p,float d) {
    float t=cue.y;
    vec2 b=(p-form.xy)/form.z;
    float hull=disk(abs(b.y+.22*b.x*b.x),.105,.065)*disk(abs(b.x),1.,.08);
    float mast=disk(abs(b.x+b.y*wind.x/form.w),.036,.039)
               *smoothstep(-.03,.02,-b.y)*disk(-b.y,form.w,.03);
    float a=-b.y/form.w;
    float sail=(b.x-wind.x*a)*wind.y;
    float cloth=smoothstep(.12,.2,a)*disk(a,1.,.04)*smoothstep(-.07,.01,sail);
    cloth*=disk(sail,.71*sin(a*2.91),.074);
    float fiber=n(vec2(p.x*.09,p.y*1.1)+cue.w);
    float cirrus=disk(abs(p.y-17.-5.*fiber),3.,6.)*disk(abs(p.x-wind.z),44.,22.);
    d=d*(1.-.56*cirrus*smoothstep(0.,15.,t))+1.9*hull+mast+.95*cloth*(.31+fiber);
    float pane=mod(p.x-wind.w,61.+cue.z*.64);
    float screen=disk(pane,3.4,1.);
    screen+=disk(abs(mod(p.y+.7*sin(.1*p.x+t),3.)-1.),.72,.51)*disk(p.y,form.w*18.,1.);
    d+=screen*smoothstep(139.,176.,t)*1.45;
    return d;
}
)";

static const char *flight = R"(
// Six geese. The wrist lags the upper wing, the primary feathers lag the wrist.
float geese(vec2 p,float t,float closeUp){
    float age=t-mix(21.,15.,closeUp);
    float lead=age*mix(3.45,21.,closeUp)-26.;
    if(lead< -30.||lead>450.)return 0.;
    // The last row trails by at most 96; the tail reaches 20 local units.
    if(p.x<lead-122.||p.x>lead+16.)return 0.;
    float ink=0.;
    for(int i=0;i<6;i++){
        float j=float(i),row=floor((j+1.)*.5),side=mod(j,2.)*2.-1.;
        float lag=t-row*.46;
        float x=lead-row*mix(24.,32.,closeUp)+3.*sin(.73*lag+j);
        if(p.x>=x-22. && p.x<=x+11.){
            float y=mix(21.,39.,closeUp)+(3.+5.*closeUp)*sin(lag*.47+cue.z)+4.*sin(lag*.84+cue.w)
                  +side*row*(3.9+3.9*closeUp)+2.2*sin(1.05*t+j);
            vec2 b=(p-vec2(x,y))/(mix(.58,1.07,closeUp)*(1.-.066*row));
            float phase=lag*8.4+j*1.63+.32*sin(t+j);
            float bank=.19*cos(lag*.84+cue.w);
            b.y-=bank*b.x;
            float body=disk(length((b+vec2(1.,0.))*vec2(.28,1.)),1.63,.69);
            float neck=disk(abs(b.y+.35+.21*b.x),.64,.45)*disk(abs(b.x-5.),4.,.6);
            float head=disk(length(b-vec2(8.,-2.)),1.16,.56);
            float wing=0.;
            for(int k=0;k<2;k++){
                float z=float(k)*2.-1.;
                float a=phase+.23*z;
                float tip=sin(a-.78);
                float u=clamp((-b.x+3.+z*1.5)/12.,0.,1.);
                float lift=(8.*sin(a)*u+11.*tip*u*u+z*4.*u);
                float chord=(.85+2.54*sin(u*3.14))*(1.-u*.48);
                float vane=disk(abs(b.y+lift),chord,.65)*disk(abs(b.x+3.-z*1.5),6.,.6);
                wing=max(wing,vane);
            }
            float tail=disk(abs(b.y-.3*sin(.72*b.x+phase)),1.55,.9)*smoothstep(3.,8.,-b.x)*(1.-smoothstep(7.,20.,-b.x));
            ink=max(ink,max(max(wing,body),max(head,neck))+.22*tail);
        }
    }
    return ink;
}
float paint(vec2 p,float g) {
    float t=cue.y;
    float birds=geese(p,t,step(6.,cue.x));
    float water=0.;
    if(cue.x!=6.||t<47.||t>76.)water=river(p,g);
    if(cue.x<6.)return ferry(p,water)+1.46*birds;
    float d=water+birds*1.94;
    // No tributaries outside the aerial view, no fish during the flock.
    if(t<=34.)return d;
    if(t<92.){
        vec2 land=(p-vec2(150.,54.))*(1.32-.94*smoothstep(40.,83.,t));
        land.y+=1.8*sin(land.x*.157+cue.z)+.75*sin(land.x*.31+cue.w);
        float creek=land.y+17.*sin(land.x*.036+cue.z)+4.*sin(land.x*.11+cue.w);
        float reach=floor((land.x+cue.w)/54.);
        float fork=hash(vec2(reach,cue.z));
        float arm=mod(land.x+cue.w,54.)-24.-8.*fork;
        float branch=abs(creek*(.39+fork*.35)-arm-3.*sin(creek*.21+reach));
        float bank=creek*sign(fork-.5);
        float map=disk(abs(creek),2.9,1.7)+.68*disk(branch,.95,.8)*disk(bank,28.,7.)*smoothstep(0.,4.,bank);
        float forklet=abs(branch-abs(bank-15.)*.63-2.*sin(branch*.4+cue.z));
        map+=.62*disk(forklet,.58,.6)*smoothstep(13.,16.,bank)*disk(bank,32.,4.);
        map+=.24*disk(abs(creek),5.,6.)*(.35+g);
        float air=smoothstep(34.,47.,t)*(1.-smoothstep(76.,92.,t));
        d=mix(d,map,air);
    }
    // Wind and form carry the seeded leap from the C clock.
    float age=t-wind.x, duration=wind.y;
    if(age<=-.25||age>=duration+6.)return d;
    float v=clamp(age/duration,0.,1.);
    float dir=wind.z;
    vec2 b=p-form.xy;
    b.x*=dir;
    vec2 hub=vec2(form.z*v,-4.*form.w*v*(1.-v));
    float axis=atan(4.*form.w*(2.*v-1.),form.z);
    vec2 z=b-hub;
    vec2 local=vec2(dot(z,vec2(cos(axis),sin(axis))),dot(z,vec2(-sin(axis),cos(axis))));
    float u=clamp((8.-local.x)/23.,0.,1.);
    float beat=sin(age*15.4-4.68*u+wind.w);
    float curve=4.*u*u*beat-3.5*sin(u*3.14)*sin(v*3.14);
    float width=1.+4.*sin(pow(u,.68)*3.14)*(1.-.44*u);
    float fish=disk(abs(local.y-curve),width,.55)*disk(abs(local.x+3.5),11.5,.65);
    float fan=clamp((-local.x-14.)/7.,0.,1.);
    fish=max(fish,disk(abs(local.y-curve-2.*beat*fan),1.+4.*fan,.63)*disk(abs(local.x+17.),4.,.55));
    float eye=disk(length(local-vec2(5.,-1.)),.68,.36);
    float hit=age-duration;
    float ink=0.;
    for(int k=0;k<2;k++){
        float a=age-duration*float(k);
        vec2 w=b-vec2(form.z*float(k),0.);
        if(a>0.&&a<6.){
            ink+=.88*rings(w,9.*a)+1.28*disk(length(w*vec2(.49,1.)),1.+a*3.,1.6)*(1.-smoothstep(0.,4.,a));
            // All droplets have fallen by 8*.032 + 63/65 seconds.
            // Apex height <= 63^2 / (4*65), plus 2.2 for the soft edge.
            if(a<1.23 && abs(w.x)<29. && w.y<=2.2 && w.y>=-17.5){
                for(int i=0;i<9;i++){
                    float j=float(i),f=fract(j*.618+cue.z);
                    float delay=a-j*.032;
                    vec2 pos=vec2((f-.5)*54.,-29.-34.*fract(f*7.))*delay;
                    pos.y+=65.*delay*delay;
                    ink+=disk(length(w-pos),.65+f,.55)*step(0.,delay)*step(pos.y,0.);
                }
            }
        }
    }
    float visible=smoothstep(-.25,.08,age)*(1.-smoothstep(-.03,.27,hit));
    return d+visible*(fish*2.7-eye*2.65)+ink;
}
)";

static const char *stampSrc = R"(
uniform vec4 moon, cue;
float grain(vec2 p){
 vec3 q=fract(vec3(p.xyx)*vec3(.1031,.1137,.1379));
 q+=dot(q,q.yzx+19.19);
 return fract((q.x+q.y)*q.z);
}
float band(float d,float w){return 1.-smoothstep(w-.44,w+.51,abs(d));}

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
 if(cue.x<0.){
 vec2 p=gl_FragCoord.xy-vec2(8.,10.);
 float key=fb(p*.033+cue.z);
 float bloom=fb(p*vec2(.019,.046)+vec2(3.*key,cue.w));
 gl_FragColor=vec4(key,bloom,valueNoise(vec2(p.x*.054,p.y*2.2)),valueNoise(p*1.9));
 return;
 }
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
 // Depletion integrated along the arc, with fixed wetness per tuft.
 float wet=.35+.64*grain(vec2(tuft+19.,cue.w));
 float rate=(.005+.003*grain(vec2(tuft,cue.z+3.)))*(1.42-.65*wet);
 float ink=clamp(1.45*(1.-rate*184.*f),0.,1.);
 arc*=ink*smoothstep(-.12,.16,tooth+.15-.76*(1.-ink));
 // Inverse smoothstep gives brush time. A slow heel deposits a wider pool.
 float clock=.5-sin(asin(clamp(1.-2.*f,-1.,1.))/3.);
 float speed=9.2*clock*(1.-clock);
 float dwell=1./(1.+speed*speed);
 float cap=184.*max(0.,f-1.);
 float pool=band(length(vec2(r-radius,cap)),.6+width*(.8+.76*dwell));
 arc=max(arc,pool*dwell*.51*(.55+.45*tooth)*(1.-smoothstep(.99,1.02,f)));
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
   float speed=16.77*u*(1.-u);
   float dwell=1./(1.+speed*speed);
   foot*=clamp(1.45*(1.-.007*u*104.),0.,1.);
   foot=max(foot,dwell*.62*band(q.y-37.-1.16*sin(6.*u)+2.5*u,(3.16-1.96*u)*(1.+.65*dwell)));
   if(foot>max(g,arc))arrival=40.+3.1*u;
   g=max(g,foot);
 }
 float wash=0.;
 for(int i=0;i<5;i++){
   float j=float(i),v=(q.x+82.-j*8.)/160.;
   float dy=q.y-43.-grain(vec2(j,cue.w))*16.-1.8*sin(4.*v+j)-2.*v;
   wash+=.32*clamp(1.45*(1.-1.12*v),0.,1.)*band(dy,3.1)*smoothstep(0.,.13,v)*(1.-smoothstep(.42,.95,v));
 }
 gl_FragColor=vec4(arc,g,wash,(arrival-23.)/22.);
}
)";
static const char *sheetSrc = R"(
uniform sampler2D paper,brush;
uniform vec4 control,cue;
void main(){
 if(control.z< -1.5){
   vec2 q=vec2(gl_FragCoord.x,iResolution.y-gl_FragCoord.y)-iResolution.xy*.5;
   vec2 coord=(q+vec2(160.,64.))/vec2(320.,128.);
   gl_FragColor=texture2D(paper,coord);
   if(control.x>0.)gl_FragColor=mix(gl_FragColor,texture2D(brush,coord),control.x);
   if(abs(q.x)>152.||abs(q.y)>54.)gl_FragColor=vec4(.03,.05,.08,1.);
   return;
 }
 float time=control.x,reset=control.y;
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
static const char *mirrorSrc = R"(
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

 float end=smoothstep(147.,173.,t);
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
 reflected=mix(reflected,under,smoothstep(126.,145.,t));
 reflected=mix(reflected,paper,circle(sun,0.,.56));
 if(horizon>-.44){
     float ripple=fb(vec2(view.x*.17+t*.34,view.y*1.2));
     float path=exp(-abs(view.x+(ripple-.5)*12.)*.12);
     vec3 river=mix(ink,paper,clamp(.11+.57*ripple+path*smoothstep(.31,.68,ripple),0.,1.));
     reflected=mix(reflected,river,smoothstep(-.44,.5,horizon));
 }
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
 // Project one cloud front onto the mirror and the wider tabletop.
 if(t>114. && t<160.){
   vec2 air=view-vec2((t-126.)*5.,0.);
   vec4 bands=texture2D(fieldTex,(air+vec2(160.,64.))/vec2(320.,128.));
   float silk=bands.b;
   float edgeX=air.x+.63*air.y+19.*(bands.r-.5)+11.*(silk-.5);
   float front=1.-smoothstep(-6.,5.,edgeX);
   float gap=1.-smoothstep(-56.,-46.,edgeX+6.*(bands.r-.5));
   vec3 vapour=under+vec3(.11,.135,.16)*(.16+.84*silk)*front*(1.-gap);
   reflected=mix(reflected,vapour,front*(.89+.11*silk));
   reflected=mix(reflected,under+paper*circle(sun,0.,.56),gap);
   float across=q.x+.63*q.y+68.*(bloom-.5)+19.*(key-.5);
   float shade=1.-smoothstep(-38.,48.,across-(t-126.)*8.);
   room=mix(room,under,smoothstep(114.,127.,t)*shade*(.43+.47*smoothstep(.3,.75,bloom+.16*key)));
 }
 room=mix(room,reflected,border);
 float black=max(arc,base.x);
 room=mix(ink,room,exp(-vec3(1.25,.92,.57)*(stain.r*.58+.63*stain.b*1.33)));
 room=mix(room,ink,smoothstep(.01,.87,black)*(.91+.09*tooth));
 // Extinguish the reflected sky before the stand disappears.
 // Only the moon survives the wash. No circular cutout in the river.
 float veil=smoothstep(0.,1.,(t-138.)/20.+(bloom-.47)*.85+(key-.5)*.28-q.x*.0012);
 veil=mix(veil,1.,smoothstep(154.,159.,t))*smoothstep(139.,144.,t);
 room=mix(room,under+paper*circle(length(q),mix(12.,1.55,end),.67),veil);
 return mix(under,room+.049*(grain-.5)+.027*(tooth-.5),open);
}

void main(){
 vec2 p=gl_FragCoord.xy-vec2(8.,10.);
 float grain=hash(floor(p));
 float tooth=texture2D(fieldTex,gl_FragCoord.xy/vec2(320.,128.)).a;
 vec3 night=texture2D(previous,gl_FragCoord.xy/vec2(320.,128.)).rgb;
 if(cue.x>=114.){
   night.b=night.g*1.14+.018;
   night+=cue.y*max(0.,night.g-.043);
 }
 gl_FragColor=vec4(bronze(p,night,cue.x,grain,tooth),1.);
}
)";
static const char *blackSrc = R"(
uniform vec4 moon,cue;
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

vec3 darkPaper(vec2 p,float tooth){
 vec2 uv=p+vec2(cue.z,cue.w);
 float cloud=fb(uv*vec2(.035,.052));
 float drag=fb(vec2(uv.x*.047,uv.y*.49+cloud*4.));
 float lint=valueNoise(vec2(uv.x*.21,uv.y*1.51+drag*2.));
 float pool=.53*cloud+.31*drag+.16*lint;
 // Lift the dry fibres above the LCD black floor, retaining dense ink.
 float dry=smoothstep(.44,.78,pool)*(.68+.64*tooth);
 return vec3(.019,.042,.066)+vec3(.074,.094,.107)*dry
        +vec3(.021,.024,.027)*(lint-.5);
}

void main(){
 vec2 p=gl_FragCoord.xy-vec2(8.,10.);
 float wash=fb(p*.031+vec2(cue.z,0.));
 float rim=length(p-moon.xy)-moon.z+(fb(p*.067+wash*2.)-.5)*1.7;
 float sky=(.16+.65*pow(clamp(1.-p.y/moon.w,0.,1.),1.55)+.85*(wash-.33))*1.27;
 sky*=.7+.65*fb(vec2(p.x*.009,p.y*.055+wash*.67)+cue.z);
 sky*=1.-.58*exp(-max(rim,0.)*.066);
 // Blue follows green in the dry pigment. Store the static ripple mask in B.
 gl_FragColor=vec4(darkPaper(p,valueNoise(p*1.9)).rg,valueNoise(vec2(p.x*.022+cue.w,p.y*.18)),clamp(sky*.5,0.,1.)*smoothstep(-.46,.46,rim));
}
)";
static const char *wakeSrc = R"(
uniform sampler2D paperTex,fieldTex;
uniform vec4 moon,cue;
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
 return .65*valueNoise(p)+.35*valueNoise(rot*p);
}
float circle(float d,float r,float feather){return 1.-smoothstep(r-feather,r+feather,d);}

// One clock and one sheet of water across the chapter boundary.
// At t=0 the two scenes use exactly the same coordinates and light.
vec3 moonWake(vec2 p,vec3 below,float t,float grain,float tooth,vec4 paper){
 if(t>=6.)return below;
 float turn=smoothstep(-5.5,-.5,t);
 float split=smoothstep(-5.,-1.1,t);
 float dawn=smoothstep(0.,6.,t);
 vec2 q=p-vec2(moon.x,mix(44.,moon.w+9.,smoothstep(-4.7,4.,t)));
 float row=valueNoise(vec2(q.y*1.34+cue.z,t*.31));
 float chop=fb(vec2(q.x*.084+t*.19,q.y*1.13+row*.92+cue.w));
 float wash=paper.b;
 // The first concentric ripples flatten as the water recedes.
 float radius=length(q/vec2(1.+1.9*turn,1.-.58*turn));
 float front=(t+7.)*6.-radius+(wash-.5)*(1.+turn*5.);
 float train=pow(.5+.5*cos(.89*front),8.)*smoothstep(-2.,1.,front)
             *exp(-.071*max(0.,front))*smoothstep(1.,5.,radius);
 float ring=train*(.17+.34*wash)*(1.-smoothstep(-2.,3.,t));
 // Break the last glint into scattered strokes, retaining a luminous core.
 vec2 offset=q+vec2(13.*(row-.5)+6.*(chop-.5),.7*(chop-.5))*split;
 float point=circle(length(offset/vec2(1.+3.6*turn,1.-.39*turn)),1.55,.67);
 float fog=exp(-abs(offset.x)/(2.+12.*turn)-abs(q.y)/(2.+21.*turn));
 float path=smoothstep(.41,.69,chop+.18*(row-.5))*fog;
 float silver=point*(1.-split*.88)+split*(1.68*path+.16*fog)+ring;
 float body=smoothstep(-4.,2.,t)*(.065+.57*chop*chop+.085*row)*(.3+.86*wash);
 vec3 river=vec3(paper.rg,paper.g*1.14+.018)+vec3(.988,.964,.894)*clamp(silver+body,0.,1.);
 river+=(grain-.5)*.049+(tooth-.5)*.027;
 // Reveal the far bank last, leaving the water moving underneath it.
 float lift=smoothstep(0.,1.,dawn+(wash-.5)*dawn*(1.-dawn)*2.4);
 return mix(mix(below,river,smoothstep(-7.,-6.,t)),below,lift);
}

void main(){
 vec2 uv=gl_FragCoord.xy/vec2(320.,128.);
 vec2 p=gl_FragCoord.xy-vec2(8.,10.);
 vec4 paper=texture2D(paperTex,uv);
 paper.rg+=cue.y*max(0.,paper.g-.043);
 float tooth=texture2D(fieldTex,uv).a;
 float grain=hash(floor(p));
 float t=cue.x-180.;
 vec3 below=vec3(paper.rg,paper.g*1.14+.018)+vec3(.988,.964,.894)*circle(length(p-vec2(moon.x,44.)),1.55,.67);
 if(t>=0.){
   float h=p.y-moon.w;
   // wave is in [0,1], so the highest crest lifts the bank by 1.4.
   float d=2.*paper.a;
   if(h> -2.4){
       float row=valueNoise(vec2(p.y*1.28,t*.23));
       float wave=fb(vec2(.086*p.x+t*.19,p.y*1.4+row*2.+cue.z));
       float glint=circle(abs(p.x-moon.x+14.*(wave-.5)+10.*(row-.5)),moon.z*.68+max(0.,h)*.14,10.);
       float water=(.074+.61*wave*wave+.18*row)*(1.-glint*smoothstep(.16,.52,wave));
       water+=.093*sin(p.y*7.2+3.*wave+t*.59)*wave;
       d=mix(d,water,smoothstep(-1.,2.,h+wave*1.4));
   }
   below=mix(vec3(.042,.084,.129),vec3(.988,.964,.894),exp(-max(0.,d)*vec3(1.57,1.38,1.15)));
 }
 below+=.049*(grain-.5)+.027*(tooth-.5);
 gl_FragColor=vec4(moonWake(p,below,t,grain,tooth,paper),1.);
}
)";

static char source[12288];
static int programs[3],previous,held;
static unsigned seed;
static float elapsed;
static float edge[]={0,240,420,720,1020,1200,1380,1500,1620,1800};
static float sample[]={167,302,603,845,1122,1264,1410,1566,1717};
static int group[]={0,1,0,0,2,2,2,1,1};
static unsigned brushSeed;
static float pigment[4];

static unsigned scramble(unsigned x){
    x=(x^(x>>16))*0x7feb352dU;
    x=(x^(x>>15))*0x846ca68bU;
    return x^(x>>16);
}
static float pick(unsigned i){
    return (scramble(seed+i*0x9e3779b1U)>>8)*(1.f/16777216.f);
}
// The speech tail ends at x=119 and the cheek starts near x=170.
// Leave the river, reflections and final drop on the same seeded axis.
static float moonX(void){
    if(!chat)return 103+pick(1)*69;
    float radius=14+pick(3)*10;
    return 144+(2*pick(1)-1)*(25-radius);
}
// A cross-section of the JS wet brush. Exchange mass between neighbouring
// bands, letting the water evaporate. Compute only once per composition.
static void wetBrush(void){
    float water=.45f+.52f*pick(38);
    pigment[0]=1.6f;
    pigment[1]=1.12f;
    pigment[2]=.13f*pick(39);
    pigment[3]=0;
    for(int j=0;j<5;j++){
        float last=0;
        for(int k=0;k<3;k++){
            float flux=.14f*water*(pigment[k]-pigment[k+1]);
            pigment[k]+=last-flux;
            last=flux;
        }
        pigment[3]+=last;
        water*=.8f;
    }
    brushSeed=seed;
}
static float ease(float x){
    x=fmaxf(0,fminf(1,x));
    return x*x*(3-2*x);
}
static int scene(void){
    int i=0;
    while(i<8 && elapsed>=edge[i+1])i++;
    return i;
}
// Three landscape programs plus five mirror programs fit PR #17.
static int compileScene(int g,int ahead){
    strcpy(source,preamble);
    if(!g){strcat(source,tide);strcat(source,infinite);}
    if(g==1)strcat(source,willow);
    if(g==2){strcat(source,crossing);strcat(source,flight);}
    strcat(source,dispatch);
    if(g!=2)strcat(source,seam);
    strcat(source,finish);
    return ahead?tglCompileAsync(source):tglFragmentShader(source);
}

static int stamp,field,sheet[2],side,brushPass,fieldPass,mirror,black,wake;
static int picture;
static void presentScene(void){
    float show[]={0,0,-2,0,0,0,0,0};
    tglTexture(0,picture,GL_NEAREST);
    tglTexture(1,picture,GL_NEAREST);
    tglShader(fieldPass,show,8);
}
static unsigned loaded;
static float last=-1,credit;
// Jobs own copies of source, so the next group may reuse the scratch buffer.
static int request(int id,const char *src,int ahead){
    if(id && (ahead||tglShaderReady(id)))return id;
    return ahead?tglCompileAsync(src):tglFragmentShader(src);
}
static void surfaces(void){
    if(stamp)return;
    stamp=tglTarget(320,128);
    field=tglTarget(320,128);
    sheet[0]=tglTarget(320,128);
    sheet[1]=tglTarget(320,128);
}
static int prepared,darkReady;
static unsigned preparing;
static void prepare(int i,float *v){
    // Follow the actual playback position, including jumps and the wrap.
    int next=(i+1)%9,g=group[next];
    if(edge[i+1]-elapsed>12.*RATE)return;
    if(!programs[g])programs[g]=compileScene(g,1);
    if(i!=4)return;
    brushPass=request(brushPass,stampSrc,1);
    mirror=request(mirror,mirrorSrc,1);
    if(preparing!=seed){prepared=0;preparing=seed;}
    if(prepared==3||!tglShaderReady(brushPass)||!tglShaderReady(mirror))return;
    surfaces();
    // The dry layers use only seed, moon and paper grain. The diffusion
    // starts empty until second 23. Never bake two passes in one frame.
    float u[]={v[4],v[5],v[6],v[7],0,((seed*1664525u+1013904223u)>>8)*(.31f/16777216.f),v[2],v[3]};
    if(!prepared)tglPass(stamp,brushPass,u,8);
    else if(prepared==1){
        u[4]=-1;
        tglPass(field,brushPass,u,8);
    }else{
        tglTexture(0,sheet[0],GL_NEAREST);
        tglTexture(1,stamp,GL_NEAREST);
        float wet[]={0,1,-1,0,0,0,0,0};
        tglPass(sheet[1],fieldPass,wet,8);
    }
    prepared++;
}
static void glass(float s,float *v){
    surfaces();
    brushPass=request(brushPass,stampSrc,0);
    if(s>=114.-12.*RATE)black=request(black,blackSrc,s<114.);
    if(s>=173.-12.*RATE)wake=request(wake,wakeSrc,s<173.);
    if(prepared==3 && preparing==seed && s<23.){
        loaded=seed;credit=0;side=1;last=s;darkReady=0;
    }
    prepared=0;
    float u[]={v[4],v[5],v[6],v[7],s,((seed*1664525u+1013904223u)>>8)*(.31f/16777216.f),v[2],v[3]};
    int reset=last<0||loaded!=seed||s<last;
    if(reset){
        if(s<173)tglPass(stamp,brushPass,u,8);
        tglTexture(0,stamp,GL_NEAREST);
        tglTexture(1,stamp,GL_NEAREST);
        u[4]=-1;
        tglPass(field,brushPass,u,8);
        u[4]=s;
        loaded=seed;
        credit=0;side=0;
    }
    u[5]=1.8f*ease((177.f-s)/3.f);
    if(!reset && s>last)credit=fminf(4,credit+(s-last)*24/RATE);
    int steps=reset?(s>27?5:1):(int)credit;
    if(!reset)credit-=steps;
    if(s<173 && (reset||(s>=24&&last<57))){
        tglTexture(1,stamp,GL_NEAREST);
        for(int i=0;i<steps;i++){
            tglTexture(0,sheet[side],GL_NEAREST);
            float wet[]={reset?s:s-(steps-1-i)*RATE/24.f,(reset&&i==0)?1.f:0.f,-1,0,0,0,0,0};
            tglPass(sheet[1-side],fieldPass,wet,8);
            side=1-side;
        }
    }
    // Diffusion is over by second 57. The spare sheet can now hold
    // the dark wash until it is needed, even after a seek.
    if(reset)darkReady=0;
    if(!darkReady && s>=60 && black && tglShaderReady(black)){
        tglPass(sheet[1-side],black,u,8);
        darkReady=1;
    }
    last=s;
    if(s>=173){
        tglTexture(0,sheet[1-side],GL_NEAREST);
        tglTexture(1,field,GL_NEAREST);
        tglPass(picture,wake,u,8);presentScene();
        return;
    }
    mirror=request(mirror,mirrorSrc,0);
    if(s<28)tglPass(sheet[1-side],programs[2],v,20);
    tglTexture(0,stamp,GL_LINEAR);
    tglTexture(1,sheet[side],GL_LINEAR);
    tglTexture(2,field,GL_LINEAR);
    tglTexture(3,(s<28||s>=114)?sheet[1-side]:field,GL_NEAREST);
    tglPass(picture,mirror,u,8);presentScene();
}
void setup(void){
    seed=SEED;
    if(!seed)seed=scramble((unsigned)time(0)^(unsigned)clock());
    wetBrush();
    elapsed=START;
    if(elapsed<0)elapsed=pick(81)*1800;
    fieldPass=tglFragmentShader(sheetSrc);
    picture=tglTarget(320,128);
    chat=CHAT||(tglWidth()==304 && tglHeight()==108);
    tglFps(30); // standalone playback. In ZClaw the Canvas drives draw().
}
void draw(float t){
    int keys=tglKey(KEY_LEFT)+2*tglKey(KEY_RIGHT)+4*tglKey(KEY_UP)+8*tglKey(KEY_ENTER);
    int tap=keys & ~previous;
    previous=keys;
    if(tap&8)held=!held;
    if(tap&4)seed=scramble(seed+1);
    if(tap&3)elapsed=sample[(scene()+((tap&1)?8:1))%9];
    else if(!held && tglFrame()>0)elapsed+=tglDelta()*RATE;
    while(elapsed>=1800){elapsed-=1800;seed++;}
    if(seed!=brushSeed)wetBrush();
    int i=scene(),g=group[i];
    if(!programs[g]||!tglShaderReady(programs[g]))programs[g]=compileScene(g,0);
    float s=elapsed-edge[i];
    float x=moonX(),y=28+pick(2)*18;
    float r=14+pick(3)*10,h=60+pick(4)*11;
    float u[]={i,s,pick(5)*21,pick(6)*34, x,y,r,h,
               x,y,0,0, -.11f-.13f*pick(7),5+pick(8)*9,pick(9),s*.75f,
               pigment[0],pigment[1],pigment[2],pigment[3]};
    if(i==0)u[5]=h+r-(h+r-y)*ease((s-108)/122);
    if(i==1||i==7||i==8){
        float local=s;

        if(i==8)s+=120;
        u[15]=s*.75f;
        u[8]=-4-11*pick(10)-s*.07f;
        u[9]=62+pick(11)*27;
        if(i>=7){
            u[13]+=4*sinf(s*.048f);
            u[5]=y+(h+r+8-y)*ease((s-85)/110);
        }
        s=local;
        if(i==8){
            float fall=ease((s-151)/27);
            u[10]=40+15*fall;
            u[11]=10-7*fall;

            seed++;float next=moonX();seed--;
            u[4]+=(next-x)*fall;
        }
    }
    if(i==2)u[6]+=185*ease((s-182)/110);
    if(i==4||i==5){
        float a=i==4?s:180+s;
        u[1]=a;
        u[8]=254+pick(12)*44-(1.02f+pick(13)*.49f)*a;
        u[9]=h+11+pick(14)*17+1.1f*sinf(a*.74f);
        u[10]=4+22*ease(a/110);
        u[11]=1.4f+pick(15)*.65f;
        u[12]=.38f*pick(16)-.19f;
        u[13]=pick(17)>.5f?1:-1;
        u[14]=a*1.55f-45;
        u[15]=pick(18)*48-a*.4f;
    }
    if(i!=4&&i!=5)prepared=0;
    prepare(i,u);
    if(i==5||(i==6&&s<6)){glass(i==5?s:s+180,u);return;}
    if(i==6){
        u[8]=(s-16)*19-30;
        u[9]=31+pick(20)*21+8*sinf(s*.48f);
        u[10]=1.32f-.94f*ease((s-40)/43);
        u[12]=18+pick(21)*10;
        u[13]=4+pick(22)*6;
        if(s>=87){
            int j=s<100?0:s<110?1:2;
            unsigned n=640+j*256;
            u[8]=x+(j==1?40:j==2?-50:-20)+16*(pick(n+1)-.5f);
            u[9]=h+13+pick(n+2)*4;
            u[10]=(j==0?53:j==1?68:49)+12*pick(n+5);
            u[11]=(j==0?34:j==1?24:38)+5*pick(n+3);
            u[12]=j==0?91.55f:j==1?102.3f:113.1f;
            u[13]=(j==0?1.54f:j==1?1.26f:1.7f)+pick(n+4)*.13f;
            u[14]=j==1?-1:1;
            // Centre the apex, not the endpoints. Preserve the full jump.
            if(chat)u[8]=144+16*(pick(n+1)-.5f)-.5f*u[10]*u[14];
            u[15]=6*pick(n+7);
        }else{
            u[12]=200;u[13]=1;u[14]=1;u[15]=0;
        }
    }
    if(i==6 && s<13){
        // The static far bank slowly acquires the moving river's details.
        glass(s+180,u);
        tglPass(sheet[side],programs[g],u,20);
        tglTexture(0,picture,GL_NEAREST);
        tglTexture(1,sheet[side],GL_NEAREST);
        float fade[]={ease((s-6)/7),0,-2,0,0,0,0,0};
        tglShader(fieldPass,fade,8);
        return;
    }
    last=-1;
    tglPass(picture,programs[g],u,20);presentScene();
}
