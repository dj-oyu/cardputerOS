// avatar_cat model authoring. Run with three@0.180.0, from the repository root.
import * as T from 'three';
import {writeFileSync} from 'node:fs';
const viewer=new T.Vector3(0,0,1);
let id,fuku,group=0,vertices,index,faces,strokes,stars;
function vertex(p){
 const xyz=p.toArray().map(n=>Math.round(n*8192));
 if(!xyz.every(n=>Number.isInteger(n)&&Math.abs(n)<32768))throw Error(xyz);
 const key=xyz.join(',')+':'+group;
 if(!index.has(key)){index.set(key,vertices.length/4);vertices.push(...xyz,group)}
 return index.get(key);
}
function tri(a,b,c){faces.push(vertex(a),vertex(b),vertex(c))}
function edge(a,b,r=.009,c=0){
 // Keep the cylinder caps and side walls for the lion's large brass instruments.
 if(r>.105 && a.distanceToSquared(b)>1e-8){
  const axis=b.clone().sub(a).normalize();
  const x=axis.clone().cross(Math.abs(axis.y)<.95?v(0,1,0):v(1,0,0)).normalize();
  const y=axis.clone().cross(x);
  const ring=loop(16,t=>x.clone().multiplyScalar(r*cos(t*tau)).addScaledVector(y,r*sin(t*tau)));
  const face=(p,q,h)=>faces.push(vertex(p)|((c+1)<<12),vertex(q),vertex(h));
  for(let j=0;j<16;j++){
   const p=a.clone().add(ring[j]),q=a.clone().add(ring[j+1]);
   const u=b.clone().add(ring[j]),w=b.clone().add(ring[j+1]);
   face(a,q,p);face(b,u,w);face(p,q,w);face(p,w,u);
  }
  return;
 }
 if(r>0)strokes.push(vertex(a),vertex(b),Math.round(r*4096),c);
}
function dot(a,r,c=0){if(r>=.017)edge(a,a,r,c)}
function line(P,r=.009,c=0){for(let i=1;i<P.length;i++)edge(P[i-1],P[i],r,c)}
const V=T.Vector3, v=(x,y,z)=>new V(x,y,z),{PI,sin,cos,sqrt,abs,max,min,exp}=Math;
const colors=[0x54edcb,0x276b75,0x388e97,0xcaffef,0xffcd76,0x113b46,0x07151f,0x8fc3ff,0xff452c,0xffeee0,0xed832d,0x240f14,0x8c391e];
const wardrobes={
 1:[0xffa2cc,0x4e375f,0xa879db,0xfff0e6,0xffcf71,0x452444,0x160e27,0xc299ff,0xff3759,0xfffbf2,0xff7195],
 5:[0xb99860,0x27394b,0x638093,0xe4cca2,0xc29c56,0x213147,0x0a1423,0x7a92a2,0xa83942,0xddd3b9,0x916834]};
function curve(P,r=.009,c=0,n=10){line(new T.CatmullRomCurve3(P).getPoints(n),r,c)}
function loop(n,fn){return Array.from({length:n+1},(_,i)=>fn(i/n))}
function oval(fn,r=.01,c=0,n=16){line(loop(n,k=>fn(cos(k*PI*2),sin(k*PI*2))),r,c)}
// chin to crown: y, half-width, anterior and posterior depths
const profiles=[
 [],
 [[-.73,.06,.36,-.13],[-.62,.51,.56,-.43],[-.39,.83,.68,-.70],[-.1,.93,.735,-.81],[.32,.86,.69,-.79],[.62,.65,.53,-.65],[.81,.35,.29,-.38],[.86,.03,.015,-.07]],
 [[-.74,.04,.48,-.15],[-.6,.41,.62,-.41],[-.39,.79,.69,-.59],[-.15,.96,.70,-.74],[.14,.81,.685,-.72],[.44,.745,.58,-.61],[.61,.5,.405,-.44],[.7,.035,.02,-.12]],
 [[-.71,.04,.41,-.14],[-.59,.45,.59,-.41],[-.34,.77,.71,-.66],[-.06,.855,.745,-.78],[.27,.84,.725,-.82],[.61,.665,.57,-.70],[.80,.39,.355,-.46],[.873,.04,.01,-.15]],
 [[-.79,.08,.35,-.21],[-.73,.51,.52,-.43],[-.56,.91,.64,-.64],[-.28,1.11,.705,-.76],[.03,1.05,.74,-.77],[.45,.832,.58,-.63],[.64,.51,.39,-.42],[.72,.035,.03,-.08]],
 [[-.903,.035,.64,.01],[-.817,.275,.698,-.21],[-.575,.516,.658,-.405],[-.04,.73,.715,-.79],[.30,.69,.701,-.838],[.64,.63,.559,-.71],[.865,.4,.31,-.41],[.945,.04,.012,-.145]],
 [[-.862,.032,.62,.13],[-.755,.242,.683,-.16],[-.47,.566,.697,-.39],[-.22,.682,.726,-.63],[.12,.708,.729,-.798],[.512,.681,.622,-.754],[.81,.47,.393,-.505],[.938,.04,.017,-.11]],
 [[-.955,.026,.593,.08],[-.783,.216,.67,-.2],[-.412,.539,.69,-.46],[-.101,.64,.721,-.73],[.33,.661,.673,-.758],[.677,.57,.53,-.66],[.85,.35,.343,-.441],[.93,.03,.01,-.119]],
 [[-.731,.045,.55,-.05],[-.62,.34,.684,-.3],[-.443,.65,.702,-.46],[-.154,.878,.73,-.69],[.117,.798,.722,-.825],[.381,.723,.665,-.801],[.633,.522,.47,-.643],[.758,.256,.22,-.449],[.796,.035,.002,-.245]]
,[[ -.84,.052,.42,0],[-.66,.435,.624,-.335],[-.375,.797,.683,-.641],[-.043,.884,.748,-.743],[.39,.791,.72,-.736],[.653,.595,.55,-.5],[.813,.31,.317,-.33],[.856,.03,.015,-.08]]
];
const vents=[v(),v()];
const tau=2*PI;
function shaft(t){return t*3.35-.51*sin(3.35*t)}
function geneva(phase){
 // Geneva crank above the star. The pin travels tangent to the slot at both limits.
 const D=.389,N=5,step=tau/N,r=D*sin(step/2),stop=(PI-step)/2;
 const drive=phase*2.0+.2,cycle=Math.floor((drive+PI)/tau),a=drive-cycle*tau;
 const pinX=r*sin(a),pinY=D-r*cos(a);
 const star=PI/2-cycle*step-(abs(a)<stop?Math.atan2(pinX,pinY):Math.sign(a)*step/2);
 const engaged=abs(a)<stop;
 const ratio=engaged?r*(D*cos(a)-r)/(pinX*pinX+pinY*pinY):0;
 return {star,step,N,drive,r,D,pinX,pinY,engaged,ratio};
}
function valve(t){
 const g=geneva(shaft(t));
 const speed=g.ratio*6.7*(1-.51*cos(3.35*t));
 return max(0,speed/(6.7*1.51*g.r/(g.D-g.r)))**.45;
}
function movement(phase){
 const {star,step,N,drive,r,D,pinX,pinY,engaged}=geneva(phase);
 // A round roller below an Archimedean snail rests on the outer envelope.
 // Evaluate both the live flank and the trailing tip, including tip roll-off.
 const cam=phase*2+.71,R=.04,small=.136,rise=.164;
 const profile=u=>small+rise*u;
 const at=u=>{const h=u*tau-cam;return [profile(u)*sin(h),-profile(u)*cos(h)]};
 let reach=small+R;
 const tip=cam/tau%1;
 for(let j=-24;j<=24;j++){
  const u=max(0,min(1,tip+j/384)),[x,y]=at(u);
  if(abs(x)<R)reach=max(reach,-y+sqrt(R*R-x*x));
 }
 const [x,y]=at(1);
 if(abs(x)<R)reach=max(reach,-y+sqrt(R*R-x*x));
 return {star,step,N,drive,r,D,pinX,pinY,engaged,at,cam,reach,bite:(reach-small-R)/rise};
}
function cheek(s,m){
 const {star,step,N,drive,r,D,pinX,pinY,engaged,at,cam,reach,bite}=m;
 const left=s<0;
 // Each plate is canted outward. Coordinates here are local to its axle.
 const O=v(s*1.138,left?-.205:-.089,.415);
 const P=(x,y,z=0)=>O.clone().add(v(.927*x+.375*s*z,y,-.375*s*x+.927*z));
 const radial=(a,k,z=0,y=0)=>P(k*cos(a),y+k*sin(a),z);
 function ring(y,k,z,c,w=.009){line(loop(36,u=>radial(u*tau,k,z,y)),w,c)}
 function plate(y,k,z,c){edge(P(0,y,z-.046),P(0,y,z),k,c)}
 function outline(path,c,w=.009){
  const h=P(0,0,-.014);
  for(let i=1;i<path.length;i++)tri(h,path[i-1],path[i]);
  line(path,w,c);
 }
 const pivot=v(s*.77,-.35,.214).add(v(0,-.137,.423).applyAxisAngle(v(1,0,0),.395*bite));
 edge(v(s*.78,-.165,.175),P(0,0,-.119),.085,12);
 plate(0,.335,-.077,11);ring(0,.333,-.07,12,.009);
 if(left){
  plate(D,.182,-.079,11);
  group=6;
  const rim=[];
  for(let k=0;k<N;k++){
   const a=star+k*step;
   const slot=(l,w)=>P(l*cos(a)-w*sin(a),l*sin(a)+w*cos(a),.006);
   rim.push(slot(.319,-.032),slot(.14,-.032));
   for(let j=1;j<=8;j++)rim.push(slot(.14-.032*sin(PI*j/8),-.032*cos(PI*j/8)));
   rim.push(slot(.319,.032));
   for(let j=0;j<=12;j++){
    const b=(j/12-.5)*2.0,ang=a+step*.5;
    const x=D-.185*cos(b),y=.185*sin(b);
    rim.push(P(x*cos(ang)-y*sin(ang),x*sin(ang)+y*cos(ang),.006));
   }
   const b=a+step/2;
   edge(radial(b,.096,.014),radial(b,.17,.014),.013,10);
   dot(radial(b,.168,.028),.023,k===0?8:4);
  }
  rim.push(rim[0]);outline(rim,4,.010);
  ring(0,.083,.02,10);dot(P(0,0,.036),.041,12);
  edge(P(0,0,.08),radial(star+.5*step,.154,.08),.012,0);
  group=0;
  // Relieved locking sector, pin arm and bright roller.
  const sector=loop(32,u=>radial(drive-PI/2+1.26+(tau-2.52)*u,.172,.017,D));
  line([P(0,D,.017),...sector,P(0,D,.017)],.013,10);
  edge(P(0,D,.048),P(pinX,pinY,.048),.018,9);
  dot(P(0,D,.055),.044,4);dot(P(pinX,pinY,.06),.028,engaged?0:8);
  edge(P(0,-.274,-.086),pivot,.021,12);
 }else{
  group=7;
  const rim=loop(84,u=>{const [x,y]=at(u);return P(x,y,.01)});
  rim.push(rim[0]);outline(rim,4,.012);
  line(loop(56,u=>{const [x,y]=at(u);return P(x*.82,y*.82,.023)}),.009,10);
  for(let i=0;i<5;i++){
   const u=(i+.52)/5,[x,y]=at(u);
   edge(P(x*.24,y*.24,.036),P(x*.78,y*.78,.036),.011,12);
   dot(P(x*.68,y*.68,.046),.014,9);
  }
  ring(0,.06,.05,4);dot(P(0,0,.066),.027,8);
  const [x,y]=at(1);dot(P(x,y,.039),.02,0);
  group=0;
  // Guided tappet and pinned link to the moving mandible.
  const foot=P(0,-reach-.125,.045);
  edge(P(0,-reach,.029),foot,.019,10);
  edge(foot,pivot,.023,10);dot(foot,.029,9);
  ring(-reach,.04,.044,0,.012);dot(P(0,-reach,.045),.016,9);
  edge(P(-.056,-.341,-.02),P(.056,-.341,-.02),.016,12);
  // Counter-rotating input gear tucked above the barrel.
  const a=tau/11;
  group=8;
  const teeth=[];
  for(let i=0;i<11;i++)for(const [d,r] of [[0,.111],[.21,.14],[.59,.14],[.81,.111]])teeth.push(radial(cam*1.5+(i+d)*a,r,.006,.355));
  plate(.355,.12,-.024,11);line([...teeth,teeth[0]],.009,4);
  for(let j=0;j<3;j++)edge(P(0,.355,.021),radial(cam*1.5+j*tau/3,.097,.021,.355),.01,10);
  dot(P(0,.355,.024),.029,0);group=0;
 }
 dot(pivot,.037,4);
}

function engine(t){
 const phase=shaft(t);
 const rpm=.5-.5*cos(3.35*t);
 const m=movement(phase);
 return {phase,rpm,bite:m.bite,m};
}
function lion(t,{phase,rpm,bite,m}){
 function disc(x,y,z,r,c){edge(v(x,y,z-.026),v(x,y,z),r,c)}
 function ring(x,y,z,r,wire,c,n=28){oval((a,b)=>v(x+r*a,y+r*b,z),wire,c,n)}
 // Faceted lacquered helmet, hollow below the hinge.
 const rim=loop(24,k=>v(.993*sin(tau*k),.167+.745*cos(tau*k),.27));
 const back=loop(24,k=>v(.83*sin(tau*k),.19+.665*cos(tau*k),-.52));
 for(let i=1;i<rim.length;i++){
  tri(rim[i-1],rim[i],v(0,.18,.48));tri(back[i],back[i-1],v(0,.18,-.83));
  tri(rim[i-1],rim[i],back[i]);tri(rim[i-1],back[i],back[i-1]);
  if(i%2===0)line([rim[i],back[i],v(0,.18,-.83)],.011,10);
 }
 line(rim,.032,8);line(back,.02,4);
 for(const s of [-1,1]){
  const P=(x,y,z)=>v(x*s,y,z);
  // Angled exhaust stack, rolled brass mouth and ceramic ignition plug.
  const pipe=P(1.28,.56,-.04),axis=P(.81,.586,0).normalize();
  const joint=h=>pipe.clone().addScaledVector(axis,h);
  curve([P(.75,.01,-.06),P(1.08,.19,-.06),joint(-.27),pipe],.089,12);
  for(const h of [-.25,-.17,-.046,0])edge(joint(h-.03),joint(h),.107,h===0?4:10);
  edge(pipe,joint(.012),.077,6);
  if(valve(t)>.01)edge(joint(.012),joint(.026),.073*valve(t),0);
  vents[s>0?1:0].copy(joint(.012));
  // The insulator is the rigid outer ear. Its ignition lead bends at the
  // terminal and returns to the socket beside the dial, with a short lag.
  const swivel=u=>{

   const q=(u+(s<0?0:1.62)+4.6)%4.6;
   const hit=(when,d)=>exp(-(((q-when)/d)**2));
   return .028*sin(3.35*u+s)+.302*hit(.8,.095)-.083*hit(.96,.088)
          +.136*hit(1.13,.082)+.225*hit(3.35,.152)-.05*hit(3.57,.11);
  };
  group=s<0?1:2;
  const pivot=P(.892,.514,.22),socket=P(.34,.719,.22);
  const turnEar=(pt,delay=0)=>pt.sub(pivot).applyAxisAngle(v(0,0,-s),swivel(t-delay)).add(pivot);
  const plug=h=>turnEar(P(.933+.052*h,.507+h,.22));
  edge(P(.734,.413,.094),pivot,.076,12);
  edge(pivot,plug(.055),.087,10);
  dot(pivot,.082,4);
  edge(plug(.02),plug(.447),.052,12);
  edge(plug(.048),plug(.142),.077,10);
  for(let k=0;k<5;k++)edge(plug(.155+k*.052),plug(.19+k*.052),.068,9);
  edge(plug(.405),plug(.496),.035,4);
  edge(plug(.47),plug(.536),.052,12);
  const lead=new T.CatmullRomCurve3([plug(.533),turnEar(P(.969,1.215,.22),.023),
    turnEar(P(.947,1.427,.22),.052),turnEar(P(.882,1.403,.22),.062),
    turnEar(P(.598,1.113,.22),.045),socket]).getPoints(25);
  const bowl=turnEar(P(.755,.803,.22),.021);
  earShell([plug(.04),...lead],bowl,lead[10].y-bowl.y,.61,10,10);
  line(lead,.033,8);
  const lining=lead.map(a=>a.clone().lerp(bowl,.225).add(v(0,0,.017)));
  line(lining,.012,4);
  curve([lining[0],turnEar(P(.819,.841,.22)),turnEar(P(.729,.698,.22)),socket],.013,4);
  for(let k=0;k<3;k++){
   const h=.105*k;
   curve([[.805,.787+h],[.751,.762+h],[.65+h*.47,.758+h]].map(([x,y])=>turnEar(P(x,y,.22)).add(v(0,0,.014))),.011,10,5);
  }
  edge(socket,P(.29,.688,.11),.054,12);dot(socket,.044,4);
  group=0;
  const brow=.062*bite;
  const arch=[P(.126,.344,.827),P(.28,.542+brow,.791),P(.545,.607+brow,.671),P(.827,.463+brow,.592),P(.915,.539+brow,.44)];
  curve(arch,.053,8,16);curve(arch.map(p=>p.clone().add(v(0,.065,.014))),.014,4,16);
  for(let k=0;k<6;k++){
   const a=k*.439+.344;
   curve([P(.478+.357*cos(a),.174+.36*sin(a)+brow,.684),P(.478+.414*cos(a+.15),.174+.401*sin(a+.15)+brow,.68),P(.478+.34*cos(a+.35),.174+.35*sin(a+.35)+brow,.69)],.014,9,5);
  }
  // Rotating painted eyes with a jeweled pupil.
  const x=.452*s,y=.154;
  edge(P(.452,y,.239),P(.452,y,.715),.335,11);
  for(let k=0;k<3;k++)ring(x,y,.36+.144*k,.338,.012,k===2?4:10);
  for(let j=0;j<8;j++){
   const a=tau*j/8;
   edge(P(.452+.326*cos(a),y+.326*sin(a),.32),P(.452+.326*cos(a),y+.326*sin(a),.72),.009,10);
  }
  disc(x,y,.72,.354,11);ring(x,y,.754,.342,.032,8);ring(x,y,.783,.29,.017,4);
  if(s<0){
   // The barrel turns slowly behind the balance. The outer stud stays fixed.
   const polar=(a,r,z)=>v(x+r*cos(a),y+r*sin(a),z);
   disc(x,y,.772,.271,6);
   const wind=-phase*.15;
   line(loop(100,u=>polar(wind+tau*3.5*u,.045+.227*u,.789)),.009,10);
   ring(x,y,.798,.269,.008,4,36);
   const beat=2*PI*3.6*t;
   const swing=0;
   // Blue steel hairspring, pinned to the revolving collet and the fixed stud.
   const spring=loop(96,u=>{
    const a=-.67-(tau*2.75-swing)*(1-u);
    return polar(a,.032+.134*u+.012*sin(PI*u)*sin(beat),.827);
   });
   line(spring,.0085,0);
   edge(spring.at(-1),polar(-.67,.262,.816),.009,2);
   dot(polar(-.67,.258,.83),.018,9);
   // Split brass rim with paired timing weights and a ruby cap jewel.
   ring(x,y,.867,.202,.014,4,36);
   group=4;
   for(let k=0;k<2;k++){
    const a=swing+k*PI+.27;
    edge(polar(a,.036,.867),polar(a,.195,.867),.012,4);
    line(loop(9,u=>polar(a+.42*(u-.5),.213,.869)),.019,10);
    dot(polar(a,.214,.884),.021,9);
    dot(polar(a+PI/2,.201,.874),.014,4);
   }
   group=0;
   disc(x,y,.882,.052,4);dot(v(x,y,.898),.038,8);
   dot(v(x-.012,y+.011,.932),.011,9);
   for(let k=0;k<8;k++)dot(polar(k*PI/4,.292,.8),.014,9);
  }else{
   disc(x,y,.801,.25,9);ring(x,y,.808,.231,.019,10);
   const dx=x+s*(-.033+.051*sin(phase*2)),dy=y+.054*cos(phase*2);
   disc(dx,dy,.836,.173,6);ring(dx,dy,.849,.13,.012,0,20);
   dot(v(dx-.038,dy+.049,.86),.043,9);dot(v(dx+.066,dy-.04,.861),.019,4);
   for(let k=0;k<10;k++){
    const a=phase*s+k*tau/10;
    dot(v(x+.288*cos(a),y+.288*sin(a),.802),.015,9);
   }
  }
  cheek(s,m);
  // Coiled nostrils and scalloped upper lip.
  line(loop(22,u=>P(.144+(.124-.098*u)*cos(1.72+u*8),-.145+(.094-.072*u)*sin(1.72+u*8),1.03)),.022,4);
  curve([P(0,-.214,1.032),P(.166,-.275,1.011),P(.395,-.241,.964),P(.673,-.286,.767),P(.781,-.174,.597)],.047,8);
  curve([P(0,-.251,1.078),P(.215,-.301,1.028),P(.491,-.281,.944),P(.74,-.302,.742)],.013,4);
  for(let k=0;k<3;k++)curve([P(.42,-.224,.966),P(.722,-.309-.072*k,.793),P(.832,-.16-.084*k,.598)],.009,k===0?4:10);
 }
 // Brow-mounted brass tachometer.
 edge(v(0,.73,.114),v(0,.73,.548),.312,11);
 for(let i=0;i<3;i++)ring(0,.73,.21+.12*i,.314,.01,10);
 disc(0,.73,.548,.328,11);ring(0,.73,.562,.313,.022,10);ring(0,.73,.59,.276,.012,4);
 const dial=(k,r,z)=>v(r*cos(PI*(1.2-1.4*k)),.73+r*sin(PI*(1.2-1.4*k)),z);
 for(let i=0;i<=16;i++)edge(dial(i/16,.231,.606),dial(i/16,i%4?.196:.158,.606),i%4?.008:.012,i>=13?8:9);
 line(loop(10,k=>dial(.765+.235*k,.246,.617)),.009,8);
 group=5;
 edge(dial(.5,.19,.633),v(0,.73,.633),.015,8);dot(v(0,.73,.64),.033,4);
 group=0;
 line([v(-.07,.629,.615),v(.07,.629,.615)],.011,0);
 // Pivot around the temples; the upper teeth stay with the shell.
 const jaw=(x,y,z)=>v(x,-.35,.214).add(v(0,y+.35,z-.214).applyAxisAngle(v(1,0,0),.395*bite));
 for(const s of [-1,1]){
  const H=v(.845*s,-.35,.214),L=jaw(.77*s,-.486,.637),J=jaw(.68*s,-.56,.74);
  tri(H,L,v(.705*s,-.268,.72));tri(L,J,v(.705*s,-.268,.72));
  line([H,L,J],.038,8);dot(H,.061,4);
  edge(v(.822*s,-.209,-.154),H,.036,10);
  // Copper scrollwork on the side of the casque.
  line(loop(36,u=>v(s*(.963-.045*sin(u*PI*4)),.137+(.335-.265*u)*sin(4*PI*u),-.119+(.293-.218*u)*cos(4*PI*u))),.017,10);
  dot(v(.976*s,.137,-.107),.037,4);
 }
 for(let k=-3;k<=3;k++){
  const x=k*.168,z=.968-.51*x*x;
  const upper=v(x,-.301,z),lower=jaw(x,-.578,z);
  edge(upper,v(x,-.427-.038*(abs(k)===3),z),.077,9);
  edge(lower,jaw(x,-.477,z),.076,9);
 }
 const lip=loop(20,u=>{const x=u*1.54-.77;return jaw(x,-.586+.1*x*x,.983-.584*x*x)});
 line(lip,.061,8);line(lip.map(p=>p.clone().add(v(0,-.071,.009))),.014,4);
 for(let k=1;k<lip.length;k++){
  const top=x=>v(x,-.327,.895-.58*x*x);
  tri(lip[k-1],lip[k],top(lip[k].x));tri(top(lip[k].x),top(lip[k-1].x),lip[k-1]);
 }
 for(let j=-8;j<=8;j++){
  const x=j*.063,z=.88-.43*x*x,h=.298-.14*abs(x);
  curve([jaw(x,-.653,z),jaw(x*1.07,-.713,z),jaw(x*1.09+.043*sin(5*t+j*.14),-.66-h,z-.071)],.012,abs(j)%3===0?4:9,4);
 }
}

// Tangent-plane projection, east left, then a rigid 2D rotation and uniform scale.
const wenchang=[[0.2175, 0.49287, 6.53], [0.08793, 0.58047, 3.78], [-0.05702, 0.66113, 4.6], [-0.17037, 0.60797, 3.12], [-0.2175, 0.49287, 4.46], [-0.12896, 0.50105, 4.82]];
// The aperture is in one XY plane. Round the back toward a low pole,
// tapering the depth toward the tip. Trace the silhouette for any camera yaw.
function earShell(border,pole,height,depth,ink,wire){
 const first=border[0],last=border.at(-1);
 const rootArc=loop(10,u=>{
  const q=last.clone().lerp(first,u);
  q.y-=.118*sin(PI*u);
  return q;
 });
 border=border.concat(rootArc.slice(1,-1));
 const n=border.length;
 const panel=tri;
 const rings=loop(10,u=>border.map((p,j)=>{
  const a=u*PI/2,q=p.clone().lerp(pole,1-cos(a));
  const h=max(0,(q.y-pole.y)/height);
  q.z-=depth*sin(a)*(1-.64*h*h);
  q.e=Math.round(u*10)*n+(u===1?0:j);
  return q;
 }));
 for(let j=0;j<n;j++){
  const k=(j+1)%n;
  tri(border[j],border[k],pole);
  for(let r=1;r<=10;r++){
   const a=rings[r-1],b=rings[r];
   panel(a[j],a[k],b[j]);
   if(r<10)panel(a[k],b[k],b[j]);
  }
 }
 for(const r of [3,6])line([...rings[r],rings[r][0]],.005,wire);
}
function model(t){
 const mask=id===9,cat=id<=4||id===8||mask,human=!cat,girl=id===6||id===7,real=id===8,kid=id===3;
 const pr=profiles[id],low=pr[0][0],high=pr.at(-1)[0];
 function section(y){
  let i=1;while(i<pr.length-1&&y>pr[i][0])i++;
  const p=pr[i-1],q=pr[i],f=min(1,max(0,(y-p[0])/(q[0]-p[0])));
  const prev=pr[max(0,i-2)],next=pr[min(i+1,pr.length-1)];
  return p.map((x,k)=>{const m=(q[k]-prev[k])*(q[0]-p[0])/(q[0]-prev[0]),n=(next[k]-p[k])*(q[0]-p[0])/(next[0]-p[0]);
   return x+(q[k]-x)*f*f*(3-2*f)+f*(1-f)*((1-f)*m-f*n)});

 }
 function shell(y,a){
  const [,r,z,b]=section(y),m=(z+b)/2;
  return v(sin(a)*r,y,m+(z-m)*cos(a));
 }
 function facePt(x,y,lift=.014){
  const [,r,z,b]=section(y);
  return v(x,y,(z+b)/2+(z-b)/2*sqrt(max(0,1-(x/r)**2))+lift);
 }
 const rows=real?22:14,cols=real?40:32;
 const bands=loop(rows,k=>loop(cols,j=>shell(low+(high-low)*k,j*2*PI)));
 const polygon=tri;
 bands.forEach((row,i)=>row.forEach((a,j)=>a.k=i*cols+j%cols));
 for(let i=1;i<=rows;i++)for(let j=1;j<=cols;j++){
  const a=bands[i-1][j-1],b=bands[i-1][j],c=bands[i][j],d=bands[i][j-1];
  polygon(a,b,c);polygon(a,c,d);
 }
 for(const row of [bands[0],bands.at(-1)])line(row,.007,2);
 // Sparse latitude and longitude wires skirt the eye sockets.
 for(let i=1;i<rows;i++){
  if(!real&&![3,5,7,9,11,12].includes(i))continue;
  if(real&&i%2&&i<10)continue;
  const row=bands[i],y=row[0].y,skip=wardrobes[id]?7:y>.43||y<-.55?0:real?6:human?7:6;
  line(row.slice(skip,cols-skip+1),real?.006:.0065,real?2:1);
 }
 for(let j=0;j<cols;j+=(real?2:4)){
  const side=min(j,cols-j)/cols;
  const pts=bands.map(row=>row[j]);
  if(side<.19&&wardrobes[id])continue;
  if(side<.19)line(pts.filter(a=>a.y>(real?.32:.48)),.0055,5);
  else line(pts,.007,real?2:1);
 }
 const blink=1-.975*Math.pow(max(0,cos((t-2.1)*1.89)),142);
 for(const s of [-1,1]){
  const P=(x,y,z)=>v(x*s,y,z),F=(x,y,d)=>facePt(x*s,y,d);
  group=s<0?1:2;const flick=0;
  const [tx,ty,ex,ey]=[[],[.914,1.16,.88,.19],[.775,.994,.77,.235],[.852,1.105,.813,.235],[.846,.852,.931,.21],[.837,1.135,.70,.28],[.884,1.213,.705,.393],[.764,1.27,.658,.35],[.876,1.183,.805,.31],[.935,1.12,.838,.28]][id];
  const z=.30,top=ty-flick*.55,x=tx+flick;
  const base=P(.27,human?.781:high*.8,z),rim=P(ex,ey,z);
  const outside=new T.CatmullRomCurve3([base,
   P(.27+(x-.27)*.58,base.y+(top-base.y)*.65,z),
   P(x-.087,top-.021,z),P(x-.032,top,z),P(x,top-.068,z),
   P((ex+x)*.5+.026,(ey+top)*.5,z),P(ex+.018,ey+.079,z),rim]).getPoints(24);
  const ink=(mask||fuku)?4:0;
  const cup=P(.685+.2*flick,ey+.34*(top-ey),z);
  earShell(outside,cup,top-cup.y,.68,ink,2);
  line(outside,.013,ink);
  const inner=outside.map(p=>p.clone().lerp(cup,.255).add(v(0,0,.014)));
  line(inner,(mask||fuku||id===1||id===5)?.019:.009,(mask||fuku||id===1||id===5)?8:2);
  if(real||kid||mask)for(let k=1;k<=4;k++){
   const a=inner.at(-1-k*2);line([a,a.clone().lerp(cup,.39).add(v(-.05*s,.04,.018))],.007,2);
  }
  group=0;
  const [cx,cy,rx,ry,slant]=[[],[.394,-.015,.238,.282,.029],[.389,.059,.217,.064,.063],[.365,-.076,.201,.19,.026],[.452,-.061,.209,.095,0],[.316,.048,.194,.062,.039],[.305,-.067,.168,.19,.031],[.289,.006,.177,.216,.002],[.375,.083,.194,.113,.037],[.367,.022,.213,.083,.083]][id];
  const eye=(u,h,z=.035)=>F(cx+rx*u,cy+u*slant+ry*h*blink,z+.049*(1-u*u));
  const iris=(u,h)=>eye(u-.074,h,id===5?.039:.061);
  // Variable-width strokes follow the facial surface in local coordinates.
  const paint=(points,width,ink,lift=.048)=>{
   const spline=new T.CatmullRomCurve3(points.map(([x,y])=>v(x,y,0)));
   const pts=spline.getPoints(28).map(p=>F(p.x,p.y,lift));
   for(let j=0;j<28;j++){
    const r=width*(.09+.91*sin(PI*(j+.5)/28)**.66);
    edge(pts[j],pts[j+1],r,ink);dot(pts[j],r,ink);
   }
  };
  group=3;
  if(id===1){
   // Large foreshortened irises, a scalloped upper lid and a catchlight
   // locked to the same side of both eyes.
   const lift=(u,h,depth)=>F(cx+rx*u,cy+u*slant+ry*h*blink,(depth-.04)*.28+.019+.018*(1-u*u));
   const lid=(k,sign)=>lift(-cos(PI*k),sign*sin(PI*k)**.87*(sign===1?1:.88),.051);
   const top=loop(22,k=>lid(k,1));
   line(top,.021,3);
   line(loop(20,k=>lid(k,-1)),.011,0);
   if(blink>.09 && viewer.clone().normalize().dot(v(.49*s,0,.87))>0.04){
    const gl=(u,h,z=.081)=>lift(u-.079+.028*s*sin(t*1.9),h,z);
    oval((x,y)=>gl(.693*x,.846*y+.055),.013,7,25);
    line(loop(15,u=>gl(.62*cos(PI*u),-.705*sin(PI*u)+.07,.091)),.025*blink,0);
    line(loop(12,u=>gl(.414*cos(PI*u),-.513*sin(PI*u)+.056,.096)),.013*blink,10);
    const gem=gl(-.231*s,.304,.129);
    dot(gem,.042*blink,9);
    for(let i=0;i<4;i++){
     const a=PI*i*.5,tip=gem.clone().add(v(.076*cos(a),.098*sin(a)*blink,0));
     edge(gem,tip,.011*blink,9);
    }
    dot(gl(.328*s,.121,.131),.022*blink,9);
    dot(gl(.18*s,-.486,.121),.016*blink,4);
   }
   for(let k=0;k<3;k++){
    const a=top[18-k];
    curve([a,a.clone().add(v(s*.049,.01,.004)),a.clone().add(v(s*(.118-.022*k),.074+.009*k,.008))],.013-.002*k,3,5);
   }
  }else if(id===4){
   curve([F(.234,-.105),F(.34,-.002),F(.484,.03),F(.58,.01),F(.65,-.059)],.022,fuku?9:3);
   curve([F(.438,-.076),F(.552,-.088),F(.615,-.104)],.007,2);
  }else{
   const round=(id===1||kid||id===6),up=loop(12,j=>eye(2*j-1,round?sqrt(max(0,4*j*(1-j))):sin(PI*j)**.79));
   const down=loop(12,j=>eye(2*j-1,-(round?sqrt(max(0,4*j*(1-j))):sin(PI*j)**.92)*(id===7?1.12:.87)));
   line(up,girl?.021:.015,mask?9:id===2?4:3);
   line(down,round?.012:.009,mask?9:0);
   if(blink>.11){
    const iw=id===1?.67:kid?.63:real?.37:mask?.255:id===2?.135:id===5?.285:.58;
    oval((x,y)=>iris(iw*x,.835*y),.009,id===2||real||(mask||fuku)?4:0,16);
    if(id===1||kid||girl){
     const glint=iris(-.238*s,.39);glint.z+=.028;
     dot(glint,id===7?.034:.029*blink,3);
     dot(iris(.29*s,-.348),.014*blink,4);
     if(id===7){
      const a=iris(.125,-.062);a.z+=.035;
      for(let i=0;i<4;i++)edge(a,a.clone().add(v(.046*cos(i*PI/2),.069*sin(i*PI/2),0)),.008,3);
     }
    }else line([iris(0,-.69),iris(0,.683)],real?.013:.011,4);
   }
   if(girl||id===1)for(let k=0;k<(id===7?5:2);k++){
    const a=up[11-k];edge(a,a.clone().add(v(s*(.075-k*.011),.054+.014*k,.02)),.009,3);
   }
   if(human||real||kid){
    const y=cy+ry+.084;
    curve([F(cx-rx,y+(id===5?-.055:0)),F(cx+.05,y+.065),F(cx+rx+.029,y+.02)],id===5?.019:.008,id===5?9:2);
   }
  }
  group=0;
  const [ny,nz,nw,depth]=[[],[-.301,.791,.04,.715],[-.221,.971,.086,.884],[-.301,.904,.067,.862],[-.235,.767,.081,.712],[-.214,1.002,.088,.875],[-.327,.822,.034,.737],[-.32,.864,.035,.744],[-.175,1.105,.116,.988],[-.224,.971,.106,.932]][id];
  const N=P(0,ny,nz),L=P(nw,ny-.009,nz-.024),D=P(0,ny-nw*.78,nz-.01),lip=P(0,ny-.12,depth+.033);
  const bridge=F(.092,.121,.041);
  tri(F(0,.148),bridge,L);tri(F(0,.148),L,N);tri(N,L,D);
  tri(L,bridge,F(.233,ny));tri(D,L,lip);
  if(!girl||s===1)line([N,L,D],girl?.008:.013,4);
  if(real||id===5||id===2||kid||mask){
   curve([bridge,F(.081,.012,.135),L],.009,id===2||mask?4:2);
  }
  if(girl){
   if(id===7&&s===1)line([F(.044,-.166,.05),N,L],.006,2);
   const ym=id===7?-.555:-.515;
   curve([F(0,ym,.039),F(.08,ym+.012,.042),F(.147,ym+.053,.04)],.01,3);
   if(id===7)line([F(0,ym-.069),F(.053,ym-.058)],.006,4);
  }else{
   const scale=id===4?1.35:id===1?.65:1;
   const pad=P(.135*scale,lip.y-.058,depth+.03),out=P(.267*scale,lip.y+.03,depth-.053);
   if(s>0)edge(D,lip,.01);
   curve([lip,pad,out],fuku?.015:.011,fuku?9:3);
   tri(lip,pad,out);tri(lip,out,L);tri(out,L,F(.395,ny-.056));tri(lip,pad,F(.16,lip.y-.105));
   if(real||kid||id===5||mask){
    curve([L,P(.21,ny-.013,depth+.013),out,F(.418,lip.y+.034)],.007,2);
    curve([pad,F(.19,lip.y-.141,.036),F(0,lip.y-.164,.044)],.008,2);
    for(let k=0;k<3;k++)dot(P(.131+.033*k,ny-.065-.015*(k%2),depth+.041),.009,0);
   }
   if(real){
    for(let k=1;k<=4;k++){
     const u=k/5;
     curve([P(.107,.219,.755),P(.142+.05*u,.015,.859),P(.15+.129*u,-.134,.925-.118*u),P(.261+.152*u,-.224,.865-.154*u)],.005,2);
     curve([P(.02,-.257-u*.067,1.067),P(.154,-.192-u*.17,1.058),P(.291,-.262-u*.117,.893),F(.445,-.326-u*.064,.034)],.0055,2);
    }
    for(let k=0;k<4;k++){
     curve([P(.18,-.003-k*.027,.779),P(.391,-.074-k*.035,.711),F(.595,.031-k*.079,.031),F(.744,.104-k*.067,.019)],.005,1);
    }
    curve([F(.409,-.423,.039),F(.298,-.533,.061),F(0,-.592,.067)],.008,2);
    for(let j=0;j<3;j++)curve([F(.15,.212+j*.075),F(.424,.32+j*.076),F(.637,.24+j*.07)],.006,1);
    for(let j=0;j<4;j++)curve([F(.544,-.089-.063*j),F(.682,-.024-.088*j),F(.786,.042-.097*j)],.005,2);
    curve([F(.134,.252),F(.158,.036,.098),L],.006,2);
   }
  }
  const baseY=girl?-.291:id===5?-.413:id===1?-.306:ny-.036;
  for(let j=0;j<(girl?2:3);j++){
   const a=girl?.431:id===5?.397:id===1?.647:id===4?.6:.273;
   let start=F(a,baseY-.055*j,.044);
   if(!girl&&id!==1&&id!==4&&id!==5)start=P(a,baseY-.047*j,depth-.032);
   const end=P((girl?.823:id===5?.957:id===1?1.163:1.48)-j*.036,baseY+.14-j*.187+.026*sin(t*3+j),girl?.545:.52);
   if(id===2)end.y+=.138;
   curve([start,start.clone().lerp(end,.5).add(v(0,id===2?.089:.031,.054)),end],id===5?.005:girl?.008:.007,id===2||(mask||fuku)?4:0,5);
  }
  if(mask){
   const stroke=(pts,r=.012,c=8)=>curve(pts.map(([x,y])=>F(x,y,.073)),r,c,18);
   // Swept brows, a second ivory hook, flame crest and cloud curls.
   stroke([[.093,-.083],[.149,.134],[.318,.278],[.573,.348],[.693,.325],[.608,.239],[.41,.204],[.214,.098]],.024);
   stroke([[.153,.003],[.268,.144],[.473,.199],[.652,.26],[.69,.355]],.011,9);
   stroke([[.171,-.127],[.344,-.163],[.565,-.044],[.702,.105],[.704,.279]],.024);
   stroke([[.208,-.11],[.345,-.111],[.554,.003],[.659,.153]],.009,9);
   stroke([[.14,.14],[.215,.348],[.386,.476],[.518,.603],[.46,.449],[.33,.396],[.282,.332]],.012,4);
   stroke([[.075,.245],[.133,.481],[.265,.664],[.142,.77],[.157,.654],[.068,.49],[.0,.383]],.021,8);
   stroke([[0,.099],[.051,.261],[0,.38]],.014,9);
   stroke([[.313,-.28],[.58,-.153],[.755,-.005],[.731,-.232],[.52,-.416],[.294,-.553],[.109,-.535]],.02,8);
   stroke([[.366,-.463],[.557,-.34],[.672,-.207],[.596,-.192],[.489,-.286],[.558,-.269]],.012,9);
   stroke([[0,-.732],[.198,-.642],[.302,-.55],[.154,-.629],[.063,-.564]],.012,4);
   stroke([[.145,-.152],[.25,-.413],[.127,-.452],[.011,-.405]],.013,8);
   line([P(.7,-.432,.36),P(.771,-.661,.391)],.008,4);
   dot(P(.771,-.662,.391),.04,4);
   for(let k=-1;k<2;k++)line([P(.771,-.696,.391),P(.80+k*.032,-.979+.02*abs(k),.441)],.012,8);
   if(s===1)oval((x,y)=>F(.069*x,.586+.092*y,.081),.011,4);
  }
  if(id===1){
   // Winged vermilion eye mask and lotus crown.
   paint([[.078,-.101],[.112,.153],[.233,.297],[.466,.337],[.686,.31],[.82,.417],[.763,.214],[.66,.099]],.034,8);
   paint([[.127,.216],[.315,.379],[.523,.412],[.683,.373],[.774,.45]],.012,4);
   paint([[.174,-.247],[.31,-.348],[.53,-.347],[.71,-.227],[.82,-.06],[.763,-.266],[.574,-.434],[.286,-.499]],.022,8);
   paint([[.112,.3],[.279,.507],[.495,.586],[.597,.665],[.497,.469],[.333,.439]],.022,8);
   if(s===1){

    stars=wenchang.map(([x,y])=>vertex(F(x,y,.061)));
   }
   for(let j=0;j<3;j++)edge(F(.516+j*.06,-.241+.034*j,.065),F(.48+j*.06,-.302+.034*j,.065),.009,10);
   const t1=F(.763,-.091),t2=P(1.061,-.137,.287),t3=F(.756,-.346),t4=P(.923,-.337,.357),t5=F(.537,-.59);
   tri(t1,t2,t3);tri(t3,t4,t5);
   line([t1,t2,t3,t4,t5],.012,3);
   const jewel=P(.855+.033*sin(3*t+s),-.489,.401);
   edge(t4,jewel,.006,4);
   line(loop(4,j=>jewel.clone().add(v(.044*sin(tau*j),.061*cos(tau*j),0))),.009,4);
   dot(jewel,.017,8);
   if(s===1){

    curve([P(-.076,-.479,.742),P(-.057,-.522,.703),P(0,-.551,.684),P(.057,-.522,.703),P(.076,-.479,.742)],.011,3);
    curve([P(-.048,-.525,.713),P(0,-.511,.723),P(.048,-.525,.713)],.013,10);
   }
  }
  if(id===2){
   // Sumi-like tapered whorls and alternating tabby stripes.
   for(let j=0;j<3;j++){
    const a=F(.146+j*.102,.565-.034*j),b=F(.061+.151*j,.219+.05*j);
    curve([a,F(.105+j*.116,.425),b,F(.157+j*.122,.428),a],.009,j===0?4:0);
    curve([F(.793-.026*j,.131-.13*j),F(.706,.033-.111*j),F(.52,-.081-.086*j)],.009,j===1?4:0);
   }
   curve([F(.22,.179),F(.46,.24),F(.626,.289)],.01,0);
   if(s===1)line(loop(28,k=>F(.422+(.17-.14*k)*cos(k*PI*3),-.327+(.116-.106*k)*sin(k*PI*3),.043)),.008,4);
  }
  if(id===4){
   for(let i=0;i<3;i++)edge(F(.46+i*.075,-.255),F(.417+i*.075,-.336),.009,4);
   if(!fuku)curve([F(.32,.172),F(.429,.207),F(.53,.178)],.009,2);
  }
  if(fuku){
   const stripe=(ps,r=.011,c=8)=>curve(ps.map(([x,y])=>F(x,y,.041)),r,c,18);
   // Lift the cheeks around the closed eye instead of copying the fierce brow.
   stripe([[.155,-.115],[.191,.039],[.387,.162],[.611,.135],[.775,.203],[.719,.088],[.584,.073]],.021);
   stripe([[.233,-.15],[.388,-.209],[.595,-.176],[.752,-.076],[.812,.077]],.015);
   stripe([[.194,.176],[.319,.284],[.488,.283],[.615,.354],[.556,.256],[.34,.212]],.012,4);
   stripe([[.123,.022],[.089,.211],[.238,.432],[.305,.534],[.32,.396],[.248,.287]],.018);
   stripe([[0,.16],[.069,.308],[0,.431]],.01,9);
   stripe([[.052,.44],[.131,.534],[.112,.643]],.014,8);
   stripe([[.75,-.154],[.873,-.093],[.945,-.112],[.904,-.29],[.751,-.397],[.514,-.485],[.365,-.604]],.021);
   stripe([[.708,-.315],[.817,-.23],[.842,-.175],[.797,-.19],[.76,-.241]],.009,9);
   stripe([[.09,-.554],[.235,-.513],[.302,-.525],[.222,-.585],[.12,-.614],[0,-.717]],.013,8);
   stripe([[.042,-.691],[.157,-.678],[.333,-.622]],.007,4);
   if(s===1){
    oval((x,y)=>F(x*.099,.525+.081*y,.069),.012,4);
    line([F(-.029,.492,.072),F(.029,.492,.072),F(.029,.557,.072),F(-.029,.557,.072),F(-.029,.492,.072)],.008,4);
   }
   const jewel=P(.823,-.64,.398);
   edge(P(.812,-.462,.38),jewel,.008,4);dot(jewel,.039,4);
   for(let k=-1;k<2;k++)line([P(.823,-.665,.398),P(.823+.032*k+.043*sin(t*3+s),-.889+.015*abs(k),.401)],.011,8);
  }
  if(id===5){
   // Opera brows and long hooked cheek strokes, muted lacquer and old brass.
   paint([[.066,.124],[.148,.273],[.359,.369],[.538,.483],[.548,.332],[.469,.269],[.322,.259]],.036,8);
   paint([[.081,.237],[.185,.356],[.436,.471],[.525,.597]],.012,4);
   paint([[.117,.027],[.308,-.063],[.484,-.018],[.602,.17],[.636,.293],[.655,.032],[.561,-.147],[.398,-.244]],.029,8);
   paint([[.412,-.161],[.564,-.019],[.601,.081]],.011,4);
   paint([[.517,-.37],[.603,-.124],[.467,-.255],[.409,-.313]],.018,2);
   paint([[.049,.253],[.138,.465],[.31,.627],[.392,.792],[.219,.691],[.07,.495]],.019,2);
   paint([[.009,.365],[.068,.57],[0,.783]],.012,4);
   paint([[.111,.599],[.171,.731],[.122,.833]],.016,8);
   paint([[.104,.138],[.061,-.057],[.119,-.207]],.009,4,.132);
   // Swept moustache with a separate waxed curl, and a tapered goatee.
   curve([P(.02,-.321,.999),P(.169,-.357,.964),P(.362,-.355,.83),P(.523,-.26,.611),P(.451,-.282,.672)],.02,9,19);
   curve([P(.055,-.362,.98),P(.188,-.407,.937),P(.319,-.41,.811),P(.469,-.343,.646)],.01,4);
   paint([[.402,-.426],[.298,-.545],[.247,-.738],[.15,-.787]],.017,8);
   paint([[.323,-.461],[.222,-.524],[.132,-.663]],.01,4);
   line([P(0,-.967,.584),P(.126,-.674,.706),P(0,-.628,.756)],.011,4);
   line([P(0,-.921,.615),P(.047,-.7,.746)],.008,9);
   if(s===1)dot(F(0,.576,.086),.033,8);
  }
  if(girl){
   // Tapered, swept bangs and hanging side locks.
   function lock(A,B,C,width,c){
    const center=new T.QuadraticBezierCurve3(A,B,C).getPoints(12);
    const lr=[-1,1].map(sign=>center.map((p,i)=>p.clone().add(v(s*sign*width*sin(PI*i/12),0,-sign*.026*sin(PI*i/12)))));
    line(lr[0],.01,c);line(lr[1],.009,c);
    for(let i=1;i<center.length;i++){tri(lr[0][i-1],lr[1][i-1],lr[1][i]);tri(lr[0][i-1],lr[1][i],lr[0][i])}
   }
   if(id===6){
    lock(P(.019,.93,.189),P(.21,.629,.918),P(.096,.19,.819),.096,0);
    lock(P(.081,.907,.236),P(.56,.669,.783),P(.554,.041,.649),.129,2);
    lock(P(.45,.75,.314),P(.917,.138,.398),P(.53,-.712,.515),.101,0);
    lock(P(.612,.574,.051),P(.993,-.277,.081),P(.429,-.873,-.067),.121,2);
    if(s===1)for(let k=0;k<2;k++)line([P(.478,.512-.09*k,.715),P(.673,.31-.09*k,.603)],.014,4);
   }else{
    lock(P(-.195,.89,.255),P(.206,.335,.961),P(.59,.226,.561),.103,0);
    lock(P(.046,.908,.152),P(.846,.68,.651),P(.558,-.27,.541),.115,2);
    for(let k=0;k<3;k++){
     const curl=loop(34,j=>P(.685+.124*sin(j*8+k*.54+t*.09)+k*.06,.57-1.544*j+.034*k,.172+.19*cos(j*8+k*.54)+.055*k));
     curve(curl,.009,k===0?0:2,34);
    }
    const jewel=P(.625,-.538,.574);
    line([P(.622,-.312,.544),jewel],.006,4);
    oval((x,y)=>jewel.clone().add(v(.044*x,.077*y,0)),.008,4,6);
   }
  }
 }
}

for(const skin of [0,1,2,5,9]){
 id=skin||4; fuku=!skin;
 index=new Map();vertices=[];faces=[];strokes=[];stars=[];
 if(id===2)lion(.44,engine(.44));else model(.44);
 const palette=colors.map((c,i)=>wardrobes[id]?.[i]??c);
 const count=vertices.length/4;
 if(count>4096||faces.length/3>65535||strokes.length/4>65535)throw Error('oversize');
 const adjacency=new Map(),contours=[];
 for(let i=0;i<faces.length;i+=3)for(let j=0;j<3;j++){
  if(faces[i]>=4096)continue;
  const a=faces[i+j],b=faces[i+(j+1)%3],key=a*65536+b,rev=b*65536+a;
  if(a===b)continue;
  if(adjacency.has(rev)){
   contours.push(a,b,adjacency.get(rev),i/3);adjacency.delete(rev);
  }else adjacency.set(key,i/3);
 }
 const words=[0xd302,count,faces.length/3,strokes.length/4,stars.length,contours.length/4,
  ...palette.flatMap(c=>[c&65535,c>>>16]),...vertices,...faces,...strokes,...stars,...contours];
 const data=Buffer.alloc(words.length*2);
 words.forEach((n,i)=>data.writeUInt16LE(n&65535,i*2));
 writeFileSync('examples/zclaw/avatar/layers/avatar_cat-'+skin+'.mesh',data);
 console.log(skin,count,faces.length/3,strokes.length/4,stars.length,data.length);
}
