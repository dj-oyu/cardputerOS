from math import pi,sin,cos,atan2
from cmath import exp,phase
from pathlib import Path
import json,sys,hands
import make_parts as pen
from make_parts import flat,line,body,oval,ink,white,red,cap,send
from a12 import Frame,ease
src=json.loads(Path('joint12.json').read_text())
pieces={p.stem:json.loads(p.read_text()) for p in Path('pieces').glob('*.json') if p.stem!='order'}
def xy(z):return z.real,z.imag
def unit(t):return exp(1j*t)
weight=json.loads(Path('weight.json').read_text())
orbit='orbit' in sys.argv
gaze_mode=sys.argv[sys.argv.index('--gaze')+1] if '--gaze' in sys.argv else "B"
if gaze_mode:import gaze
def camera(i):
 # Zero velocity and acceleration at the two locked camera positions.
 t=max(0,min(1,(i-4)/26))
 return t*t*t*(10-15*t+6*t*t)
def mix(a,b,t):return a+(b-a)*t
def transfer(frame,v):
 # One half step of A09, with the apex timed to the glasses push.
 t=12.4*ease((frame+1)/31)+.6*ease((frame-30)/10)
 n=int(t)
 def sample(k):
  return [a+(b-a)*(t-n) for a,b in zip(weight[n][k],weight[n+1][k])]
 def point(k,at):
  x,y,z,w,qx,qy,qz=sample(k)
  return at+complex(154*(x*cos(v*1.04)-y*sin(v*1.04)),(weight[6][k][2]-z)*130),2*(qy*cos(v*.75)-qx*sin(v*.75))
 hip,hr=point('pelvis',203+664j)
 low,lr=point('lumbar',203+592j)
 rib,rr=point('body',196+478j)
 neck,nr=point('neck',195+381j)
 def shift(z,c,src,angle):return c+(z-src)*unit(angle)
 def shoulder(j):
  k=('armL','armR')[j]
  pos=sample(k)
  z=(mix(110+486j,151+477j,v)) if not j else (mix(267+450j,263+451j,v))
  return z+rib.real-196+complex((pos[0]-sample('body')[0]-weight[12][k][0]+weight[12]['body'][0])*85-v*(pos[1]-weight[12][k][1])*80,(weight[12][k][2]-pos[2])*119)
 return hip,hr,low,lr,rib,rr,neck,shoulder(0),shoulder(1)
def projection(i,v):
 r=src[i]; f=Frame(i,r)
 angle=1.04*v
 def delta(k,base):
  x,y,z,*_=[a-b for a,b in zip(r[k],r[base])]
  return complex((cos(angle)*x-sin(angle)*y)*168,-z*159)
 hip,hr,low,lr,rib,rr,head,shoulder,far=transfer(i,v)
 tilt=mix(f.r,f.r*.66-.024*f.chin+.06,v)
 chin=f.chin
 # Head-relative contact on the near rim, before the common neck rotation.
 contact=(mix(90+305j,201+300j,v))+1j*(f.slide-chin)
 g=head+(contact-(195+381j))*unit(tilt)
 u=ease((i-5)/17)
 wrist=tilt*u+(.13*v-.04)*(1-u) + (.22-.15*v)*ease((i-7)/3)*(1-ease((i-10)/3))
 handScale=.96
 hit=g-((mix(20,10,v))-94j)*unit(wrist)*handScale

 elbow=shoulder+delta('foreL','armL')+v*ease((i-12)/9)*(17+35j)
 # Offset retargeting for the mascot's large head and shortened torso.
 start=hip+((mix(104+609j,151+607j,v))-(203+664j))*unit(hr)
 palm=start+delta('palmL','armL')-base('palmL','armL',v)
 t=ease((i-10)/13)
 palm=palm*(1-t)+hit*t+complex(10-17*v,14)*ease((i-7)/6)*(1-ease((i-14)/6))

 far-=v*(13+3j)
 farE=mix(381+526j,351+540j,v)
 farW=mix(316+613j,306+608j,v)
 farW=hip+(farW-(203+664j))*unit(hr)
 farE+=.57*(far-(mix(267+450j,263+451j,v)))+.43*(farW-(mix(316+613j,306+608j,v)))
 clav=rib-16*unit(rr);other=rib+16*unit(rr)
 L=mix(180+422j,203+423j,v)
 R=mix(197+417j,218+414j,v)
 L=head+(L-(195+381j))*unit(rr+.09)
 R=head+(R-(195+381j))*unit(rr+.09)
 ears=[]
 for j,key in enumerate(('earL','earR')):
  def bend(row):
   return 2*(row[key][5]-row['neck'][5])
  lag=src[max(i-4,0)]['neck'][5]-r['neck'][5]
  ears.append((0,bend(r)-bend(src[0])+lag*(1.2 if j else .8)))
 return [(0,0),(clav,0),(other,0),(shoulder-clav,0),(far-other,0),
 (elbow-shoulder,0),(farE-far,0),(palm-elbow,wrist),(farW-farE,0),
 (L-clav,(mix(-.03,.14,v))+rr+.09),(R-other,(mix(-.236,-.18,v))+rr+.09),
 (head,tilt),(1j*(f.slide-chin),0),
 (hip,hr),((low-hip)/unit(hr),lr-hr),((rib-low)/unit(lr),rr-lr),*ears]
def base(k,b,v):
 x,y,z,*_=[a-c for a,c in zip(src[0][k],src[0][b])]
 return complex((cos(1.04*v)*x-sin(1.04*v)*y)*168,-z*159)
delta0=[base('armL','scapL',v) for v in (0,1)]
palm0=[base('palmL','armL',v) for v in (0,1)]
if 'input' in sys.argv:
 for v in range(1 if orbit else 2):
  for i in range(48):
   for p,r in projection(i,camera(i) if orbit else v):print(*xy(p),r)
 sys.exit()
def begin():pen.layer=dict(paths=[],pivot=(0,0))
def emit(paths,z=0,a=1,b=None):
 if b is None:b=1j*a
 for f,s,w,path,closed in paths:
  ops=[]
  for j,pts in enumerate(path):
   cmd='M' if j==0 else 'Q' if len(pts)==4 else 'L'
   for x,y in zip(pts[::2],pts[1::2]):
    point=z+x*a+y*b
    if deform:point=deform(point)
    pos=84+49j+.8*point
    cmd+=' %.3f %.3f'%xy(pos)
   ops.append(cmd)
  if closed:ops.append('Z')
  print(f,s,w*.8,len(ops),' '.join(ops),file=out)
def flush(*args):emit(pen.layer['paths'],*args);begin()
def part(n,offset=0,a=1,center=0,sx=1):
 item=pieces[n];p=complex(*item['pivot'])
 emit(item['paths'],offset+a*(p-center),a*sx,a*1j)
def interpolate(path1,path2,t):
 return [tuple(mix(u,w,t) for u,w in zip(p,q)) for p,q in zip(path1,path2)]
def contour(path,origin):
 # Sample each outline from its leftmost point, equally spaced along arcs.
 from bisect import bisect_left
 pts=[]
 for p in path:
  end=complex(*p[-2:])+origin
  if len(p)==4:
   start=pts[-1];ctrl=complex(*p[:2])+origin
   for k in range(1,25):
    t=k/25
    pts.append(start*(1-t)**2+ctrl*2*t*(1-t)+end*t*t)
  pts.append(end)
 if pts[-1]==pts[0]:pts.pop()
 k=min(range(len(pts)),key=lambda j:pts[j].real)
 pts=pts[k:]+pts[:k+1]
 lengths=[0]
 for p,q in zip(pts,pts[1:]):lengths.append(lengths[-1]+abs(p-q))
 result=[]
 for j in range(112):
  d=lengths[-1]*j/112
  k=max(1,bisect_left(lengths,d))
  result.append(mix(pts[k-1],pts[k],(d-lengths[k-1])/(lengths[k]-lengths[k-1])))
 return result
def figure(v,i,mat):
 global deform
 deform=None
 f=Frame(i,src[i])
 P=[complex(*mat[k:k+2]) for k in range(0,len(mat),4)]
 A=[complex(*mat[k+2:k+4]) for k in range(0,len(mat),4)]
 begin()
 def arm(j):
  sh,e,w=P[3+j],P[5+j],P[7+j]
  length=abs(e-sh)
  d=(e-sh)/length
  radius=mix(32,29,v)
  # A projected cuff bows toward the shoulder as the elbow turns forward.
  depth=abs(src[i]['foreL'][1]-src[i]['armL'][1]) if not j else .2
  bow=mix(6+18*min(1,depth/.71),11,v)
  stop=length*.52
  cap((0,0),(stop,0),radius+2,radius,ink)
  cap((stop,0),(length,0),radius,radius-1,ink)
  if j and length>60:cap((stop,0),(length,0),min(radius-7,(length-60)*.85),min(radius-8,(length-60)*.85),white)
  flat(ink,(0,-radius),(stop,-radius),(stop-2*bow,0,stop,radius),(0,radius))

  send(-1,white,4,[(stop-13,-radius+4),(stop-13-2*bow,0,stop-13,radius-4)],False)
  flush(sh,d)
  if not j:return
  cap(xy(e),xy(w),radius-1,25,ink)
  cap(xy(e),xy(w),radius-8,18,white)
  flush()
 def hand(j):
  w=P[7+j];e=P[5+j]
  hands.draw(j,i,v,body,line,oval,white)
  paths=pen.layer['paths'];begin()
  a=A[7+j]*.96
  emit(paths[:1],w,a)
  cap(xy(e),xy(w),mix(24,21,v),18.6,white)
  flush()
  emit(paths[2:],w,a)
 arm(1)
 def spine(pt):
  q=[P[k]+A[k]*(pt-rest) for k,rest in zip((13,14,15),(203+664j,203+592j,196+478j))]
  t=ease((pt.imag-475)/130)
  waist=q[2]*(1-t)+q[1]*t
  t=ease((pt.imag-572)/84)
  waist=waist*(1-t)+q[0]*t
  t=ease((465-pt.imag)/55)
  if pt.imag>740:waist+=75j
  return waist*(1-t)+(P[11]+(pt-(195+381j))*unit(phase(A[15])+.09))*t
 deform=spine
 part('neck')
 M=lambda x,y:mix(x,y,v)
 if 0<v<1:
  # The shirt front turns over the ribcage while the waist stays on the pelvis.
  flat(ink,*interpolate([(91,765),(94,712,111,657),(121,549,103,494),(111,433,194,420),(282,427,296,485),(286,519,291,571),(295,625,307,655),(325,707,330,766)],
    [(109,765),(119,697,146,653),(158,621,131,544),(99,442,170,422),(235,394,282,465),(338,511,292,569),(268,614,287,659),(307,710,307,766)],v))
  send(-1,white,4,interpolate([(110,665),(192,679,304,654)],[(143,650),(235,677,288,657)],v),False)
  oval(M(214,252),M(668,664),M(15,11),M(15,11),ink)
  oval(M(214,252),M(668,664),M(10,11),M(10,11),red)
  for j,(x,y) in enumerate([(207,553),(209,598),(214,642)]):
   oval(M(x,240),M(y,[537,581,617][j]),6-v,6-v,white)
  flat(white,*interpolate([(150,441),(236,438),(204,535)],[(205,430),(249,426),(254,506)],v))
  oval(M(196,239),M(478,465),4.4-.4*v,4.4-.4*v,ink)
  flush()
  emit(pieces['pocket']['paths'],M(203+646j,239+624j),1-.28*v,1j)
 elif v:
  flat(ink,(109,765),(119,697,146,653),(158,621,131,544),(99,442,170,422),(235,394,282,465),(338,511,292,569),(268,614,287,659),(307,710,307,766))
  linecolor=0x87a5e4

  send(-1,white,4,[(143,650),(235,677,288,657)],False)
  oval(252,664,11,11,red)
  for y in (537,581,617):oval(240,y,5,5,white)
  flat(white,(205,430),(249,426),(254,506))
  oval(239,465,4,4,ink)
  flush()
  emit(pieces['pocket']['paths'],239+624j,.72,1j)
 else:
  for n in ['waist','chest','shirt-front','pocket','belt']:
   part(n)
 deform=None
 # Far sleeve sits behind the torso. Both collar leaves cover the
 # shoulder insertion, but the near arm can pass in front of them.
 arm(0)
 if v:
  L,R=P[9],P[10]
  # Turn the placket around the ribcage. Narrow the far collar and
  # keep the fold edges attached to the same neckline.
  knot=P[11]+(35+49j)*unit(phase(A[15])+.09)
  outer=L+A[9]*(-52-13j)
  farEdge=R+A[10]*(23-7j)
  def quad(c,p):return (*xy(c),*xy(p))
  if v<1:
   deform=spine
   part('stand')
   deform=None
  flat(white,xy(outer),xy(P[11]-22+10j),xy(P[11]+28+7j),xy(farEdge),xy(knot+5j))
  if v==1:body(xy(farEdge),quad(R+39+13j,R+52+43j),xy(knot+3j),xy(knot-14j))
  else:
   def leaf(name,target,z,b):
    p=pieces[name]['paths'][0][3]
    body(*[xy(M(z+b*complex(*a),x)) if len(a)==2 else quad(M(z+b*complex(*a[:2]),x[0]),M(z+b*complex(*a[2:]),x[1])) for a,x in zip(p,target)])
   corner=R+52+43j
   leaf('collar-left',[knot-14j,((knot+farEdge)/2-5j,farEdge),R+39+13j,(R+46+28j,corner),(corner,mix(corner,knot+3j,.12)),knot+3j],R,A[10])
   leaf('collar-right',[outer,(L-31+6j,knot),knot-11+32j,L-10+38j,(L-12+41j,L-15+37j),(L-58+13j,L-58+13j)],L,A[9])
  if v==1:body(xy(outer),quad(L-31+6j,knot),xy(knot-11+32j),
       quad(L-6+46j,L-15+37j),xy(L-58+13j),quad(L-60+4j,outer))
  flush()
 else:
  deform=spine
  part('stand')
  deform=None
  for j,n in enumerate(('collar-right','collar-left')):
   emit(pieces[n]['paths'],P[9+j],A[9+j])
 hand(1)
 head=195+381j;a=A[11]
 # Broad inner planes and a short folded tip, anchored to the skull.
 def ear(j):
  root=(109+218j if not j else 232+191j)+v*14
  b=A[16+j]
  # The inside and the returned flap share a crown and a lower fold.
  # Drag only the free tip. Neither hinge slides relative to the base.
  lag=phase(A[11])-phase(A[16+j])
  if not j:
   tip=lag*96
   body((73,238),(46,133,116,55),(139,29,159,30),
        (187,33,201+tip,78),(210+tip,116,198+tip,130),
        (190+tip,141,176+tip,123),(164,110,157,96),
        (117,153,128,226))
   flat(0xa2ccff,(83,224),(59,136,120,58),(140,34,157,30),
        (169,54,157,96),(117,153,128,226))
   line(6,(155,100),(169,54,157,30))
  else:
   tip=lag*145
   body((201,211),(214,95,265,98),(309,99,358+tip*.35,166),
        (399+tip,222,403+tip,268),(407+tip,308,382+tip,321),
        (360+tip,333,348+tip,305),(329+tip,255,297,135),
        (260,139,245,223))
   flat(0xa2ccff,(210,211),(222,106,265,98),(282,103,297,135),
        (260,139,245,223))
   line(6,(265,98),(282,103,298,138))
  flush(P[11]+a*(root-head)-b*root+b*v*(24+8j),b)
 ear(0)
 ear(1)
 if not v:
  for n in ['head','eyes','glasses','nose','mouth','brows']:
   if n=='eyes' and gaze_mode:continue
   x,y=pieces[n]['pivot']
   pt=P[11]+complex(*f.face(x,y,n))-head
   if n=='glasses':pt=P[12]+a*(complex(x,y)-head)
   emit(pieces[n]['paths'][:1] if n=='head' else pieces[n]['paths'],pt,a)
 else:
  def face(off=0):flush(P[11]+a*(off-head),a)
  # Three-quarter model: high brow over a narrow temple, broad rear
  # cheek and a short chin. Keep the far lens inside the cheek tangent.
  lift=f.chin
  # Quadratic arcs meet on common tangents from the rear to the crown.
  # Use the cheek tangent for the last segment as the chin rises.
  crown=[]
  for k in range(4):
   t=pi+(k+1)*pi/8
   m=t-pi/16
   crown.append((211+147*cos(m)/cos(pi/16),312+148*sin(m)/cos(pi/16),
                 211+147*cos(t),312+148*sin(t)))
  control=(339-15*(56-lift)/37,212)
  body((64,312),*crown,(254,164,(254+control[0])/2,188),
       (*control,339,268-lift),(354,305-lift,328,341-lift),
       (287,397,183,399),(132,400,97,377),(64,354,64,312))
  if v<1:
   front=contour(pieces['head']['paths'][0][3],195+294j)
   side=contour(pen.layer['paths'][0][3],0)
   begin()
   ring=[M(p,q) for p,q in zip(front,side)]
   outer=[p-7j*(ring[(k+1)%112]-ring[k-1])/abs(ring[(k+1)%112]-ring[k-1]) for k,p in enumerate(ring)]
   # Fit one quadratic per eight samples, passing through the midpoint.
   for color,curve in [(ink,outer),(white,ring)]:
    curve.append(curve[0])
    flat(color,xy(curve[0]),*[(*xy(2*curve[k+4]-.5*(curve[k]+curve[k+8])),*xy(curve[k+8])) for k in range(0,112,8)])
  face()
  line(5.8,*interpolate([(101,223),(112,205,134,206)],[(154,222),(164,197,185,196)],v))
  line(5.6,*interpolate([(201,206),(214,194,228,204)],[(222,189),(229,173,247,175)],v))
  oval(M(208,304),M(360,330),5.7-.7*v,9.8+.2*v,ink)
  face(-1j*lift)
  line(7,*interpolate([(56,301),(81,297)],[(148,326),(191,301)],v));line(7,*interpolate([(185,289),(205,286)],[(272,265),(281,261)],v))
  for x,y,rx,ry,r in [(M(139,233),M(294,285),48-6*v,47+2*v,-.34*v),(M(253,305),M(278,251),48-21*v,47-v,-.41*v)]:
   points=[complex(x,y)+unit(r)*complex(rx*cos(t),ry*sin(t)) for t in (k*pi/32 for k in range(64))]
   send(white,ink,14,[xy(p) for p in points])
  flush(P[12]-a*head,a)
  oval(M(204,294),M(319,294+.29*f.slide),8.3-1.3*v,7,red)
  face(-1j*lift)
  if not gaze_mode:
   for x,y in [(M(164,250),M(278,268)),(M(278,307),M(262,238))]:
    flat(ink,*[xy(complex(x,y)+unit(-.52*v)*complex(M(12.2,8)*cos(t),M(15,14)*sin(t))) for t in (k*pi/16 for k in range(32))])
   face(1j*((.54+.11*v)*f.slide-lift))
 if gaze_mode:
  axis=gaze.target(gaze_mode,i,v*1.04,phase(a),.14*f.chin/7)
  for j,center in enumerate([M(139+294j,233+285j),M(253+278j,305+251j)]):
   pt=center+gaze.project(axis,v,j)-1j*f.chin
   flat(ink,*[xy(pt+unit(-.52*v)*complex(M(12.2,9)*cos(t),M(15,14)*sin(t))) for t in (k*pi/16 for k in range(32))])
  flush(P[11]-a*head,a)
 e,w=P[5],P[7]
 radius=mix(32,29,v)
 # Repaint the exposed arm over the collar in one pass. Both white
 # interiors share a single elbow centre. No internal stroke at the joint.
 d=P[3]-e
 l=abs(d)
 q=min(radius-8,max(0,(l-60)*.85))
 cuff=e+d*.48
 if q>0:
  ax=d/l
  n=ax*1j
  flat(ink,xy(e-n*(radius-1)),xy(e+n*(radius-1)),xy(cuff+n*(radius-2)),(*xy(cuff+ax*20),*xy(cuff-n*(radius-2))))
 cap(xy(e),xy(w),radius-1,25,ink)
 if q>0:
  flat(white,xy(e-n*q),xy(e+n*q),xy(cuff+n*q),
       (*xy(cuff+ax*11),*xy(cuff-n*q)))
 flush()
 hand(0)
rows=Path('orbit.dat' if orbit else 'dual.dat').read_text().splitlines()
assert len(rows)==(48 if orbit else 96)
for n,row in enumerate(rows):
 v,i=divmod(n,48)
 if orbit and v:continue
 if 'test' in sys.argv and i not in (0,14,30):continue
 with open(('gaze%s-%02d.vg'%(gaze_mode,i) if gaze_mode else 'orbit-%02d.vg'%i) if orbit else 'view%d-%02d.vg'%(v,i),'w') as out:
  print(480,660,pen.paper,file=out)
  figure(camera(i) if orbit else v,i,list(map(float,row.split())))
