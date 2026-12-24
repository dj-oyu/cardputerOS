// Spring River, Flower, Moon, Night / Zhang Ruoxu. One TinyGL sketch.
// Set START to a second in [0,1800) and SEED to a nonzero word to replay.
// Left/right: neighbouring tableau. Up: new composition. Enter: hold.
#define START -1
#define SEED 0
#define RATE 1
static const char *preamble = R"(
uniform vec4 cue;     // scene, local seconds, random phase, grain phase
uniform vec4 moon;    // centre xy, radius, water level
uniform vec4 form;    // motif anchor xy and extent
uniform vec4 wind;    // slope, bend, phase, breeze
uniform vec4 brush;   // pigment in the core, shoulder, edge and wet halo
float radial(vec2 p) {
    return length(p*vec2(1.,304.*iResolution.y/(108.*iResolution.x)));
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
    float t=cue.y;
    float h=p.y-moon.w;
    float d=radial(p-moon.xy);
    float mist=n(vec2(p.x*.024+t*.009,p.y*.065+cue.z));
    float sky=(.68-p.y*.008+.28*mist)*(1.-disk(d,moon.z,.7+mist));
    float drift=sin(p.y*8.7+cue.w+t*.61);
    float light=disk(abs(p.x-moon.x+drift*9.),13.,11.);
    float ripple=n(vec2(p.x*.056+t*.27+cue.z,floor(p.y*.87)));
    float water=(.055+.39*ripple*ripple+.07*grain)*(1.-.95*light);
    return mix(max(0.,sky),water,smoothstep(-1.,1.,h));
}
float rings(vec2 p,float size) {
    float r=length(p*vec2(1.,5.));
    return (disk(abs(r-size),.84,1.)+.45*disk(abs(r-size*.73),.6,1.))
           *smoothstep(0.,5.,size)*(1.-smoothstep(19.,42.,size));
}
)";

static const char *finish = R"(
void mainImage(out vec4 color,in vec2 at) {
    vec2 p=vec2(at.x,iResolution.y-at.y)*vec2(304.,108.)/iResolution.xy;
    float g=hash(floor(p)+cue.w);
    float tooth=n(p*.31+cue.z);
    float d=paint(p+vec2(g-.5,tooth-.5)*.86,g);
    float dry=smoothstep(.48,.95,tooth)*smoothstep(.4,.86,g)*smoothstep(.53,1.4,d);
    d=max(0.,d*(.93+.16*g-.59*dry));
    vec3 paper=vec3(.976,.95,.884);
    vec3 black=vec3(.051,.092,.163);
    vec3 c=mix(black,paper,exp2(-d*vec3(2.05,1.85,1.54)));
    color=vec4(c+(g-.5)*.042,1.);
}
)";

// 1. One wet dot spreads until its edge becomes a tidal front.
static const char *tide = R"(
float paint(vec2 p,float g) {
    float t=cue.y;
    vec2 q=p-vec2(moon.x,55.);
    float f=smoothstep(0.,110.,t);
    float vein=n(q*.088+cue.z)+.47*n(q*.27+cue.w);
    float d=radial(q*vec2(1./(1.+7.*f),1.));
    float rad=3.+f*(20.+11.*vein);
    float pool=disk(d,rad,1.+4.*f)*(.71+vein)*1.3;
    return mix(pool,river(p,g),smoothstep(65.,124.,t));
}
)";

// 2, 8, 9. The same seeded bough returns in memory, with new growth.
static const char *willow = R"(
float paint(vec2 p,float g) {
    float t=cue.y;
    bool dream=cue.x==7.;
    bool end=cue.x==8.;
    vec2 b=p-form.xy;
    float u=b.x;
    float base=wind.x*u+wind.y*sin(.037*u+cue.z);
    float bark=abs(b.y-base+1.6*sin(u*.11+cue.w));
    float limb=disk(bark,max(0.,5.-u*.035),1.1)*disk(u,136.,4.);
    float sticks=0.;
    for(int i=0;i<6;i++){
        float h=fract(float(i)*.613+wind.z);
        float x=6.+float(i)*22.+h*15.;
        float y=wind.x*x+wind.y*sin(.037*x+cue.z);
        float side=sign(h-.46);
        vec2 a=vec2(x,y),c=a+vec2(13.+h*21.,side*(9.+h*17.));
        float leaf=stroke(b,a,c,1.95);
        vec2 v=b-c;
        v.x-=v.y*(h*.46-.21+.088*sin(wind.w+h*6.));
        float twig=disk(abs(v.x),.57,.73);
        float tips=disk(abs(v.x-sign(sin(v.y*.5))*mod(v.y,6.)*.86),1.13,.78);
        leaf+=max(twig,tips)*smoothstep(-1.,1.,v.y)*disk(v.y,15.+h*14.,2.);
        sticks=max(sticks,leaf);
    }
    float show=dream?smoothstep(30.,60.,t)*(1.-smoothstep(83.,111.,t)):1.;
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
        d+=disk(radial(p-moon.xy),moon.z,.86)*(1.-smoothstep(6.,76.,t))*2.;
        return d+.7*dust;
    }
    float white=smoothstep(65.,160.,t);
    return mix(d,.015,dust*smoothstep(0.,32.,t))*(1.-white);
}
)";

// 3, 4. Invert paper and moon. Carry the particles into the reflection.
static const char *infinite = R"(
float paint(vec2 p,float g) {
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
        float ground=dark*back*(1.-lunar*(1.-inside));
        return (ground+rim*.24*smoothstep(0.,68.,t))*(1.-stars*inside);
    }
    float h=(p.y-54.)*.12;
    float profile=form.x+21.*sin(p.y*.029)+12./(1.+h*h*5.)-.14*p.y;
    float memory=smoothstep(68.,113.,t)*(1.-smoothstep(140.,172.,t));
    float face=disk(abs(p.x-profile),3.,6.)*memory;
    float dust=smoothstep(.81,1.08,g+.67*face+.39*cloud-.15);
    float settle=smoothstep(204.,287.,t);
    float belt=disk(abs(p.y-72.+6.*sin(p.x*.05+turn)),9.,12.);
    float space=dark*(1.-dust);
    float water=river(p,g)*(1.-dust*belt);
    float generations=river(p,g);
    float px=p.x+cue.z+v*12.;
    float limb=mod(px,46.)-23.;
    float life=fract(.055*t+floor(px/46.)*.31);
    float height=moon.w-p.y;
    float tree=disk(abs(limb),1.5,.98)+disk(abs(abs(limb)+mod(height,8.)-9.),1.,1.1);
    generations+=tree*disk(height,34.*sin(life*3.14),4.)*smoothstep(-2.,3.,height);
    return mix(mix(space,generations,1.-smoothstep(0.,54.,t)),water,settle);
}
)";

// 5, 6. A sail, the blind and the mirror. Dry strokes gradually bury the light.
static const char *crossing = R"(
float paint(vec2 p,float g) {
    float t=cue.y;
    float d=river(p,g);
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
    d=d*(1.-.56*cirrus)+1.9*hull+mast+.95*cloth*(.31+fiber);
    float pane=mod(p.x-wind.w,61.+cue.z*.64);
    float screen=disk(pane,3.4,1.);
    screen+=disk(abs(mod(p.y+.7*sin(.1*p.x+t),3.)-1.),.72,.51)*disk(p.y,form.w*18.,1.);
    d+=screen*smoothstep(139.,176.,t)*1.45;
    vec2 q=p-moon.xy;
    float m=radial(q);
    float stain=n(vec2(q.x*.03,q.y*.31+.074*q.x)+cue.z);
    float wipe=smoothstep(209.,302.,t);
    float mirror=1.47+1.2*disk(abs(m-30.),1.7,.9);
    mirror*=1.-disk(m,moon.z,.9);
    mirror+=wipe*stain*3.6;
    mirror=mix(mirror,3.4*(1.-disk(m,2.,.75)),smoothstep(302.,348.,t));
    return mix(d,mirror,smoothstep(194.,224.,t));
}
)";

// 7. The arc is a wing, then a tributary and finally a fish.
static const char *flight = R"(
float paint(vec2 p,float g) {
    float t=cue.y;
    vec2 q=p-moon.xy;
    float d=river(p,g);
    float flock=0.;
    for(int i=0;i<6;i++){
        float j=float(i),lag=fract(wind.z+j*.71);
        vec2 z=p-form.xy+vec2(j*wind.x,abs(j-2.)*wind.y+lag*4.);
        float lift=sin(wind.w-lag*3.-abs(z.x)*.12);
        float arc=z.y+abs(z.x)*(.46+.49*lift)-z.x*z.x*.017;
        flock+=disk(abs(arc),1.25,.68)*disk(abs(z.x),11.+lag*3.,1.);
    }
    d+=flock*1.62;
    vec2 land=(p-vec2(150.,54.))*form.z;
    float creek=land.y+17.*sin(land.x*.036+cue.z)+4.*sin(land.x*.11+cue.w);
    float reach=floor((land.x+cue.w)/54.);
    float fork=hash(vec2(reach,cue.z));
    float arm=mod(land.x+cue.w,54.)-24.-8.*fork;
    float branch=abs(creek*(.39+fork*.35)-arm-3.*sin(creek*.21+reach));
    float bank=creek*sign(fork-.5);
    float map=disk(abs(creek),2.9,1.7)+.68*disk(branch,.95,.8)*disk(bank,28.,7.)*smoothstep(0.,4.,bank);
    float air=smoothstep(34.,47.,t)*(1.-smoothstep(76.,92.,t));
    float splash=mod(t-90.,11.);
    vec2 fish=q-vec2(22.*splash,moon.w+10.-moon.y-26.*sin(2.094*splash));
    float jump=disk(length(fish*vec2(.48,1.)),4.,1.)*(1.-smoothstep(1.3,1.5,splash));
    float ring=rings(p-vec2(moon.x+33.,moon.w+10.),max(0.,splash-1.5)*5.);
    if(t<21.){
        vec2 reflection=p-vec2(moon.x,moon.w+15.);
        d*=1.-disk(length(reflection*vec2(1.,2.)),11.,1.)*(1.-smoothstep(10.,21.,t));
        d+=rings(reflection,t*2.);
    }
    return mix(d,map,air)+smoothstep(87.,90.,t)*(jump+ring);
}
)";

static char source[12288];
static int programs[5],previous,held;
static unsigned seed;
static float elapsed;
static float edge[]={0,240,420,720,1020,1200,1380,1500,1620,1800};
static float sample[]={167,302,603,845,1122,1264,1410,1566,1717};
static int group[]={0,1,2,2,3,3,4,1,1};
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
static int compileScene(int g){
    const char *part=tide;
    if(g==1)part=willow;
    if(g==2)part=infinite;
    if(g==3)part=crossing;
    if(g==4)part=flight;
    strcpy(source,preamble);
    strcat(source,part);
    strcat(source,finish);
    return tglFragmentShader(source);
}
void setup(void){
    seed=SEED;
    if(!seed)seed=scramble((unsigned)time(0)^(unsigned)clock());
    wetBrush();
    elapsed=START;
    if(elapsed<0)elapsed=pick(81)*1800;
    tglFps(12);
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
    if(!programs[g])programs[g]=compileScene(g);
    float s=elapsed-edge[i],x=103+pick(1)*69,y=28+pick(2)*18;
    float r=14+pick(3)*10,h=60+pick(4)*11;
    float u[]={i,s,pick(5)*21,pick(6)*34, x,y,r,h,
               x,y,0,0, -.11f-.13f*pick(7),5+pick(8)*9,pick(9),s*.75f,
               pigment[0],pigment[1],pigment[2],pigment[3]};
    if(i==0)u[5]=h+r-(h+r-y)*ease((s-108)/122);
    if(i==1||i==7||i==8){
        u[8]=-4-11*pick(10)-s*.07f;
        u[9]=62+pick(11)*27;
        if(i==7)u[13]+=4*sinf(s*.048f);
        if(i==8){
            float fall=ease((s-151)/27);
            u[10]=40+15*fall;
            u[11]=10-7*fall;
            u[5]=56+s*.43f;
            seed++;float next=103+pick(1)*69;seed--;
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
    if(i==6){
        u[8]=(s-16)*19-30;
        u[9]=31+pick(20)*21+8*sinf(s*.48f);
        u[10]=1.32f-.94f*ease((s-40)/43);
        u[12]=18+pick(21)*10;
        u[13]=4+pick(22)*6;
        u[15]=s*8;
    }
    tglShader(programs[g],u,20);
}
