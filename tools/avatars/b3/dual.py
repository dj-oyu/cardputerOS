from math import pi,sin,cos,atan2
from cmath import exp,phase
from pathlib import Path
import json,sys,hands
import make_parts as pen
from make_parts import flat,line,body,oval,ink,white,red,cap,send
from a12 import Frame,ease
here=Path(__file__).resolve().parent
src=json.loads((here/'joint12.json').read_text())
pieces={p.stem:json.loads(p.read_text()) for p in Path('pieces').glob('*.json') if p.stem!='order'}
def xy(z):return z.real,z.imag
def unit(t):return exp(1j*t)
weight=json.loads((here/'weight.json').read_text())
akimbo='A09' in sys.argv
if akimbo:weight=json.loads((here/'akimbo.json').read_text())
origin,scale=84+49j,.8
orbit='orbit' in sys.argv
contacts=json.loads(Path('anatomy/contacts.json').read_text()) if '--contacts' in sys.argv else None

wrist_degrees=float(sys.argv[sys.argv.index("--wrist")+1]) if "--wrist" in sys.argv else -18

def draw_contact(hand,e,w,a,flush):
 contour,*creases=hand['paths']
 hands.soft_outline(contour,flat,ink,white,hand.get("hole"))
 flush(w,a)
 cap(xy(e),xy(w),20,17,white)
 flush()
 for crease in creases:line(4.3,*crease)
 flush(w,a)

gaze_mode=sys.argv[sys.argv.index('--gaze')+1] if '--gaze' in sys.argv else "B"
if gaze_mode:import gaze
def camera(i):
 if akimbo:return 1.0 if 'angle' in sys.argv else 0.0
 # Zero velocity and acceleration at the two locked camera positions.
 t=max(0,min(1,(i-4)/26))
 return t*t*t*(10-15*t+6*t*t)
def mix(a,b,t):return a+(b-a)*t
class LimbBand:
 # Local coordinates for a band on a projected limb. The axial radius
 # of the circular rim grows as the limb turns towards the camera.
 def __init__(self,start,end,fraction,rest,radius):
  span=end-start
  self.length=abs(span)
  self.axis=span/self.length if self.length else 1j
  self.center=mix(start,end,fraction)
  self.reach=self.length*(1-fraction)
  self.radius=radius
  self.depth=(max(0,1-(self.length/rest)**2)+.04)**.5-.2
 def rim(self,offset,inset,curve):
  # Quadratic approximation to the visible half of the cross section.
  r=self.radius-inset
  return [(offset,-r),(offset-2*r*self.depth*curve,0,offset,r)]

def neckline(head,rib,shoulders,rr,v):
 # Solve the projected neck from the thorax to the skull. Limit flexion
 # independently of the shirt roll so the nape cannot follow the waist.
 def limit(x,r):return max(-r,min(r,x))
 down=rib-head
 bend=limit(phase(down/1j),.32)
 axis=unit(bend)
 length=42+limit(abs(down)-97,5)
 base=head+1j*axis*length
 # The two leaves share a placket. Aim each outer fold at its own
 # clavicle, limiting cloth rotation when the shoulder is foreshortened.
 roll=limit(.55*(rr+.09)+.45*bend,.31)
 seam=unit(roll)
 leaves=[]
 for j,sh in enumerate(shoulders):
  sign=2*j-1
  rest=mix(-85, -55,v) if not j else mix(72,61,v)
  rise=((sh-rib)/seam).imag
  swing=limit(atan2(sign*rise,abs(rest)+24),.20)
  offset=(mix(-15-1j,8,v) if not j else mix(2-6j,23-9j,v))
  restAngle=mix(-.03,.14,v) if not j else mix(-.236,-.18,v)
  leaves.append((base+offset*seam,restAngle+roll+swing))
 return leaves

parents=(-1,0,0,1,2,3,4,5,6,1,2,0,11,0,13,14,11,11,15,18,13,20)
header=' '.join(map(str,(len(parents),*parents)))+'\n'
class ShirtTwist:
 # Project the change in longitude on each section of the shirt. The
 # illustrated view already contains the camera yaw at rest.
 def __init__(self,frame,v):
  def yaw(name):
   w,x,y,z=frame[name][3:7]
   return atan2(2*(w*z+x*y),1-2*(z*z+y*y))
  self.chest,self.low,self.hip=map(yaw,('body','lumbar','pelvis'))
  self.view=.55*v

 def __call__(self,y,radius=83,longitude=0):
  angle=mix(self.chest,self.low,ease((y-515)/85))
  angle=mix(angle,self.hip,ease((y-600)/64))
  a=self.view+longitude
  return radius*(sin(a+angle)-sin(a))

def clothing(keys,v,turn=0,bow=0,twist=None):
 # Anchor the pocket mouth between ribcage and waist. Rotate the entire
 # accessory as a rigid patch, independently of the spine's skin weights.
 hip,hr=keys[13]
 low=hip+keys[14][0]*unit(hr)
 lr=hr+keys[14][1]
 rib=low+keys[15][0]*unit(lr)
 rr=lr+keys[15][1]
 lean=phase((hip-rib)/1j)
 patch=mix(rr,lean,.55)
 anchor=mix(rib,hip,.40)+(50+26*v+turn*35)*unit(rr)
 if twist:
  anchor+=(twist(545,90,.57)+8*(1-v)-turn*35)*unit(rr)
  patch+=.55*atan2(twist(536,90,.57)-twist(581,90,.57),65)
 # Match the bowed shirt's projected centreline, without shearing the
 # pocket. Keep the pen cap at least a fold length below the neckline.
 head=keys[11][0]
 anchor=mix(anchor,mix(head,hip,.58)+(54+10*v+turn*35)*unit(rr*.38),bow)
 collar=keys[1][0]+keys[9][0]
 anchor+=1j*unit(patch)*max(0,91-((anchor-collar)/unit(patch)).imag)
 # Keep the bottom seam above the belt as the torso foreshortens.
 if bow and not v:
  clearance=((hip-anchor)/unit(hr)).imag
  anchor-=1j*unit(hr)*max(0,62-clearance)
 pocket=((anchor-rib)/unit(rr),patch-rr)
 pen=((5-2*v)+1j,0)
 belt=(0,0)
 buckle=(mix(11+4j,49+0j,v)+(twist(664,90) if twist else 0),0)
 return keys+[pocket,pen,belt,buckle]

def quantize(keys):
 if len(keys)!=len(parents):raise ValueError('invalid bone count')
 return [x for p,r in keys for x in (round(p.real*16),round(p.imag*16),round(r*4096))]
def pose_text(keys):
 q=quantize(keys)
 return ' '.join(str(x/(4096 if i%3==2 else 16)) for i,x in enumerate(q))+'\n'

def transfer(frame,v):
 # One half step of A09, with the apex timed to the glasses push.
 t=12.4*ease((frame+1)/31)+.6*ease((frame-30)/10)
 if akimbo:t=frame%len(weight)
 n=int(t)
 def sample(k):
  return [a+(b-a)*(t-n) for a,b in zip(weight[n][k],weight[(n+1)%len(weight)][k])]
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
def face_frame(i):
 if not akimbo:return Frame(i,src[i])
 f=Frame(0,src[0])
 r=weight[i%len(weight)]
 f.r+=2*(r['neck'][5]-weight[0]['neck'][5])+1.85*(r['pelvis'][5]-weight[0]['pelvis'][5])
 return f

def projection(i,v):
 r=src[0 if akimbo else i]; f=face_frame(i)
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

 if contacts and not akimbo:
  # Solve backwards from the moving glasses rim to the wrist.
  wrist+=wrist_degrees*pi/180*ease((i-7)/13)
  fingertip=complex(*contacts['orbit'][i][0]['tip'])
  # The near temple is a segment between the hinge and the lens.
  contact=mix(mix(56+301j,148+326j,v),mix(81+297j,191+301j,v),.47)+1j*(f.slide-chin)
  g=head+(contact-(195+381j))*unit(tilt)
  hit=g-fingertip*unit(wrist)*handScale
 elbow=shoulder+delta('foreL','armL')+v*ease((i-12)/9)*(17+35j)
 # Offset retargeting for the mascot's large head and shortened torso.
 start=hip+((mix(104+609j,151+607j,v))-(203+664j))*unit(hr)
 palm=start+delta('palmL','armL')-base('palmL','armL',v)
 t=ease((i-10)/(10 if contacts and not akimbo else 13))
 palm=palm*(1-t)+hit*t+complex(10-17*v,14)*ease((i-7)/6)*(1-ease((i-14)/6))

 far-=v*(13+3j)
 farE=mix(381+526j,351+540j,v)
 farW=mix(316+613j,306+608j,v)
 farW=hip+(farW-(203+664j))*unit(hr)
 farE+=.57*(far-(mix(267+450j,263+451j,v)))+.43*(farW-(mix(316+613j,306+608j,v)))
 if akimbo:
  # Preserve both waist contacts. Project elbow excursions about the
  # first A09 pose, also used as the entry pose of A12.
  row=weight[i%len(weight)]
  def travel(k):
   dx,dy,dz=[row[k][n]-weight[0][k][n] for n in range(3)]
   return complex(83*(dx*cos(angle)-dy*sin(angle)),-125*dz)
  elbow=transfer(0,v)[7]+base('foreL','armL',v)+travel('foreL')
  farE=mix(381+526j,351+540j,v)+travel('foreR')
  anchor=transfer(0,v)
  farE+=.57*(anchor[8]-v*(13+3j)-mix(267+450j,263+451j,v))
  offset=mix(316+613j,306+608j,v)-(203+664j)
  farE+=.43*(anchor[0]-203-664j+offset*(unit(anchor[1])-1))
  palm=start
  wrist=(0 if contacts else .13*v)-.04+hr-anchor[1]
 if contacts:
  pair=contacts['waist'][int(v)] if akimbo else contacts['orbit'][i]
  palm+=complex(*pair[0]['offset'])*unit(wrist)*handScale
  farW+=complex(*pair[1]['offset'])*unit(hr)*handScale
 clav=rib-16*unit(rr);other=rib+16*unit(rr)
 (L,la),(R,ra)=neckline(head,rib,(shoulder,far),rr,v)
 ears=[]
 for j,key in enumerate(('earL','earR')):
  def bend(row):
   return 2*(row[key][5]-row['neck'][5])
  if akimbo:
   row=weight[i%len(weight)]
   lag=weight[(i-2)%len(weight)]['body'][5]-row['body'][5]
   ears.append((0,.31*(bend(row)-bend(weight[0]))+lag*(1.1 if j else .75)))
   continue
  lag=src[max(i-4,0)]['neck'][5]-r['neck'][5]
  ears.append((0,bend(r)-bend(src[0])+lag*(1.2 if j else .8)))
 return [(0,0),(clav,0),(other,0),(shoulder-clav,0),(far-other,0),
 (elbow-shoulder,0),(farE-far,0),(palm-elbow,wrist),(farW-farE,0),
 (L-clav,la),(R-other,ra),
 (head,tilt),(1j*(f.slide-chin),0),
 (hip,hr),((low-hip)/unit(hr),lr-hr),((rib-low)/unit(lr),rr-lr),*ears]
def base(k,b,v):
 x,y,z,*_=[a-c for a,c in zip(src[0][k],src[0][b])]
 return complex((cos(1.04*v)*x-sin(1.04*v)*y)*168,-z*159)
delta0=[base('armL','scapL',v) for v in (0,1)]
palm0=[base('palmL','armL',v) for v in (0,1)]
if 'input' in sys.argv:
 print(header,end='')
 for v in range(1 if orbit else 2):
  for i in range(48):
   view=camera(i) if orbit else v
   print(pose_text(clothing(projection(i,view),view)),end="")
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
    pos=origin+scale*point
    cmd+=' %.3f %.3f'%xy(pos)
   ops.append(cmd)
  if closed:ops.append('Z')
  print(f,s,w*scale,len(ops),' '.join(ops),file=out)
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
def figure(v,i,mat,dance=None,split=None):
 global deform
 deform=None
 f=face_frame(i) if dance is None else dance.face
 P=[complex(*mat[k:k+2]) for k in range(0,len(mat),4)]
 A=[complex(*mat[k+2:k+4]) for k in range(0,len(mat),4)]
 begin()
 def arm(j):
  sh,e,w=P[3+j],P[5+j],P[7+j]
  length=abs(e-sh)
  d=(e-sh)/length
  radius=mix(32,29,v)
  # A projected cuff bows toward the shoulder as the elbow turns forward.
  depth=abs(src[0 if akimbo else i]['foreL'][1]-src[0 if akimbo else i]['armL'][1]) if not j else .2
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
  if contacts:
   hand=contacts['waist'][int(v)][j] if akimbo else contacts['orbit'][i][j]
   draw_contact(hand,mix(e,w,.65*v*j),w,A[7+j]*.96,flush)
   return
  hands.draw(j,0 if akimbo else i,v,body,line,oval,white)
  paths=pen.layer['paths'];begin()
  a=A[7+j]*.96
  emit(paths[:1],w,a)
  cap(xy(e),xy(w),mix(24,21,v),18.6,white)
  flush()
  emit(paths[2:],w,a)
 far_behind=contacts and v==1
 turning=contacts and dance is None and 0<v<1
 if dance is None:
  arm(1)
  if far_behind:hand(1)
 else:dance.arms("back",P,A,flush)
 # The collar pins belong to the shirt, even as the face passes over it.
 socket=dance.socket if dance is not None and (dance.bow or dance.clip=='A07' or dance.review) else P[11]
 def spine(pt):
  if dance is not None:
   # Turn the shirt front, leaving the outer silhouette anchored.
   if not dance.twist:pt+=dance.turn*68*max(0,1-((pt.real-211)/105)**2)*ease((665-pt.imag)/130)
   if dance.bow and pt.imag<664:
    t=max(0,min(1,(664-pt.imag)/283))
    along=mix(P[13],socket,t)
    if not v:
     # Keep the lower shirt on the lumbar joint and the placket on the ribs.
     if pt.imag<478:along=mix(socket,P[15],ease((pt.imag-381)/97))
     elif pt.imag<592:along=mix(P[15],P[14],(pt.imag-478)/114)
     else:along=mix(P[14],P[13],(pt.imag-592)/72)
    across=unit(phase(A[15])*t)
    p=along+across*(pt.real-195)+min(0,pt.imag-381)*1j
  q=[P[k]+A[k]*(pt-rest) for k,rest in zip((13,14,15),(203+664j,203+592j,196+478j))]
  t=ease((pt.imag-475)/130)
  waist=q[2]*(1-t)+q[1]*t
  t=ease((pt.imag-572)/84)
  waist=waist*(1-t)+q[0]*t
  t=ease((465-pt.imag)/55)
  if pt.imag>740:waist+=75j if dance is None else 210j
  point=waist*(1-t)+(socket+(pt-(195+381j))*unit(phase(A[15])+.09))*t
  if dance is not None and dance.bow and pt.imag<664:return mix(point,p,dance.bow*ease((664-pt.imag)/92))
  return point
 # Recover the seam from the two rig pins after animation sampling.
 seam=(P[10]-P[9])/mix(17-5j,15-9j,v)
 base=P[9]-mix(-15-1j,8,v)*seam
 top=socket
 axis=(base-top)/abs(base-top)
 across=axis/1j
 bottom=base+axis*16
 width=mix(30,22,v)
 if dance is not None and dance.review:
  # Upper insertion follows the skull. The throat and nape taper
  # separately into the collar, with their lower ends hidden by the stand.
  top=P[11]-24j*A[11]
  left=top-24*A[11]
  right=top+24*A[11]
  lower=base+13j*seam
  lo=lower-32*seam
  hi=lower+32*seam
  throat=mix(right,hi,.58)-9*seam
  nape=mix(left,lo,.58)+7*seam
  body(xy(left),xy(right),(*xy(throat),*xy(hi)),xy(lo),(*xy(nape),*xy(left)))
 else:
  body(*map(xy,(top-24-19j,top+24-19j,bottom+width*across,bottom-width*across)))
 flush()
 # Fit the shirt opening to the same socket. In a bow the original
 # projected shoulder curve can rise above the neck on the far side.
 def shirt(pt):
  p=spine(pt)
  if pt.imag>=475:return p
  local=(p-base)/seam
  inset=ease((95-abs(local.real))/60)
  return p+1j*seam*max(0,8-local.imag)*inset
 twist=dance.twist if dance else None
 def front(pt):
  return shirt(pt+twist(pt.imag))
 # Front view of the shoulder plane behind the chin. Tie the visible
 # upper back to both sleeve roots and the lower rib cage.
 if dance and dance.bow and not v:
  for j,sign in enumerate((-1,1)):
   sh=P[3+j]
   centre=P[15]
   side=sign*A[15]
   flat(ink,xy(sh-24j*A[15]),xy(sh+21j*A[15]),
        xy(centre+side*77+13j),xy(centre),xy(socket+40j))
  flush()
 deform=shirt
 M=lambda x,y:mix(x,y,v)
 if 0<v<1:
  # The shirt front turns over the ribcage while the waist stays on the pelvis.
  silhouette=interpolate([(91,765),(94,712,111,657),(121,549,103,494),(111,433,194,420),(282,427,296,485),(286,519,291,571),(295,625,307,655),(325,707,330,766)],
    [(109,765),(119,697,146,653),(158,621,131,544),(99,442,170,422),(235,394,282,465),(338,511,292,569),(268,614,287,659),(307,710,307,766)],v)
  flat(ink,*silhouette)
  if turning:
   # Move the occluding edge out to the actual side seam during the
   # orbit. Keep the hand geometry fixed and paint shirt details last.
   flush()
   deform=None
   hand(1)
   deform=shirt
   inset=68*(1-ease((v-.14)/.76))
   front_edge=[tuple(x-inset if k%2==0 else x for k,x in enumerate(segment))
               for segment in silhouette[4:]]
   flat(ink,*silhouette[:4],*front_edge)
  for j,(x,y) in enumerate([(207,553),(209,598),(214,642)]):
   oval(M(x,240),M(y,[537,581,617][j]),6-v,6-v,white)
  flat(white,*interpolate([(150,441),(236,438),(204,535)],[(205,430),(249,426),(254,506)],v))
  oval(M(196,239),M(478,465),4.4-.4*v,4.4-.4*v,ink)
  flush()
 elif v:
  flat(ink,(109,765),(119,697,146,653),(158,621,131,544),(99,442,170,422),(235,394,282,465),(338,511,292,569),(268,614,287,659),(307,710,307,766))
  for y in (537,581,617):
   oval(240+(twist(y) if twist else 0),y,5,5,white)
  if twist:
   flush()
   deform=front
  flat(white,(205,430),(249,426),(254,506))
  oval(239,465,4,4,ink)
  flush()

 elif twist:
  part('waist')
  chest=pieces['chest']
  pivot=complex(*chest['pivot'])
  emit(chest['paths'][:1],pivot)
  # Buttons are rigid disks, only their attachment points slide.
  for path,y in zip(chest['paths'][1:],(553,598,642),strict=True):
   emit([path],pivot+twist(y))
  deform=front
  part('shirt-front')
 else:
  for n in ['waist','chest','shirt-front']:
   part(n)
 deform=None
 # Parent-space details never cross the waist skinning boundary.
 sx=1-.28*v
 depth_scale=1-.47*dance.bow if dance and not v else 1
 pen.pen_shape(sx)
 flush(P[19],A[19],1j*A[19]*depth_scale)
 pen.pocket_shape(sx)
 flush(P[18],A[18],1j*A[18]*depth_scale)
 pen.belt_shape(v)
 flush(P[20],A[20])
 pen.buckle_shape(v)
 flush(P[21],A[21])
 # Far sleeve sits behind the torso. Both collar leaves cover the
 # shoulder insertion, but the near arm can pass in front of them.
 if dance is None:arm(0)
 else:dance.arms("shirt",P,A,flush)
 if v:
  if split:split("farFold")
  L,R=P[9],P[10]
  # Turn the placket around the ribcage. Narrow the far collar and
  # keep the fold edges attached to the same neckline.
  knot=base+(35+7j)*seam
  near=A[9]*unit(-.14)
  far=A[10]*unit(.18)
  outer=L+A[9]*(-52-13j)
  farEdge=R+A[10]*(23-7j)
  def quad(c,p):return (*xy(c),*xy(p))
  if v<1:
   deform=lambda pt:base+(pt-(195+423j))*seam
   part('stand')
   deform=None
  flat(white,xy(outer),xy(base-14*seam),xy(base+16*seam),xy(farEdge),xy(knot+5j))
  if v==1:body(xy(farEdge),quad(R+far*(39+13j),R+far*(52+43j)),xy(knot+3j),xy(knot-7j*seam))
  else:
   def leaf(name,target,z,b):
    p=pieces[name]['paths'][0][3]
    body(*[xy(M(z+b*complex(*a),x)) if len(a)==2 else quad(M(z+b*complex(*a[:2]),x[0]),M(z+b*complex(*a[2:]),x[1])) for a,x in zip(p,target)])
   corner=R+far*(52+43j)
   leaf('collar-left',[knot-7j*seam,((knot+farEdge)/2-5j,farEdge),R+far*(39+13j),(R+far*(46+28j),corner),(corner,mix(corner,knot+3j,.12)),knot+3j],R,A[10])
   if split:
    flush()
    split('nearFold')
   leaf('collar-right',[outer,(L+near*(-31+6j),knot),knot+near*(-11+32j),L+near*(-10+38j),(L+near*(-12+41j),L+near*(-15+37j)),(L+near*(-58+13j),L+near*(-58+13j))],L,A[9])
  if v==1 and split:
   flush()
   split("nearFold")
  if v==1:body(xy(outer),quad(L+near*(-31+6j),knot),xy(knot+near*(-11+32j)),
       quad(L+near*(-6+46j),L+near*(-15+37j)),xy(L+near*(-58+13j)),quad(L+near*(-60+4j),outer))
  flush()
 else:
  deform=lambda pt:base+(pt-(195+423j))*seam
  part('stand')
  deform=None
  for j,n in enumerate(('collar-right','collar-left')):
   emit(pieces[n]['paths'],P[9+j],A[9+j])
 if split:split("chest")
 if dance is None:
  if not far_behind and not turning:hand(1)
 else:dance.arms("chest",P,A,flush)
 head=195+381j;a=A[11]
 # Front view: rotate each surface about a horizontal neck hinge.
 # Use the same lens plane for the pupils, bridge and frame.
 pitch=getattr(f,'pitch',0)
 def pitch_surface(depth):
  def project(pt):
   q=(pt-P[11])/a
   x,y=q.real+195,q.imag+381
   z=depth(x,y) if callable(depth) else depth
   return P[11]+a*complex(q.real,q.imag*cos(pitch)+z*sin(pitch))
  return project
 if pitch:
  # The tip trails the ear root as it swings through the nod.
  pitch_surface_ear=pitch_surface(lambda x,y: 46-88*ease((210-y)/150))
  def ear_surface(pt):
   q=(pt-P[11])/a
   lag=ease((abs(q+175j)-80)/115)
   return pitch_surface_ear(pt)+a*1j*lag*80*(pitch-f.ear_pitch)
  deform=ear_surface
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
 if split:split('ear0')
 ear(0)
 if split:split('ear1')
 ear(1)
 if split:split('head')
 if not v:
  for n in ['head','eyes','glasses','nose','mouth','brows']:
   if n=='eyes' and gaze_mode:continue
   if split:split(n)
   x,y=pieces[n]['pivot']
   pt=P[11]+complex(*f.face(x,y,n))-head
   if n=='glasses':pt=P[12]+a*(complex(x,y)-head)
   if pitch:
    if n=='head':
     # The silhouette is tangent to the skull, not on the facial plane.
     # Shift the widest section up when the jaw tucks toward the chest.
     def skull(pt):
      q=(pt-P[11])/a
      h=(q.imag+91)/110
      return P[11]+a*complex(q.real*(1-.24*h*sin(pitch)),
        -91*cos(pitch)+54*sin(pitch)+110*h*(1+.2*sin(pitch)**2))
     deform=skull
    elif n=='glasses':
     deform=pitch_surface(lambda x,y: 106+86*ease((x-55)/24))
    else:
     deform=pitch_surface({'brows':48+83*ease((pitch+.06)/.21),'nose':209,'mouth':139}[n])
   emit(pieces[n]['paths'][:1] if n=='head' else pieces[n]['paths'],pt,a)
 else:
  # Leave the ear plane before projecting the oblique skull. Pitch
  # and feature depths are shared with the frontal bow.
  if pitch:deform=pitch_surface(54)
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
  if split:split('brows')
  if pitch:deform=pitch_surface(139)
  line(5.8,*interpolate([(101,223),(112,205,134,206)],[(154,222),(164,197,185,196)],v))
  line(5.6,*interpolate([(201,206),(214,194,228,204)],[(222,189),(229,173,247,175)],v))
  oval(M(208,304),M(360,330),5.7-.7*v,9.8+.2*v,ink)
  face(-1j*lift)
  if split:split('glasses')
  if pitch:deform=pitch_surface(192)
  line(7,*interpolate([(56,301),(81,297)],[(148,326),(191,301)],v));line(7,*interpolate([(185,289),(205,286)],[(272,265),(281,261)],v))
  for x,y,rx,ry,r in [(M(139,233),M(294,285),48-6*v,47+2*v,-.34*v),(M(253,305),M(278,251),48-21*v,47-v,-.41*v)]:
   points=[complex(x,y)+unit(r)*complex(rx*cos(t),ry*sin(t)) for t in (k*pi/32 for k in range(64))]
   send(white,ink,14,[xy(p) for p in points])
  flush(P[12]-a*head,a)
  if split:split('nose')
  if pitch:deform=pitch_surface(209)
  oval(M(204,294),M(319,294+.29*f.slide),8.3-1.3*v,7,red)
  face(-1j*lift)
  if not gaze_mode:
   for x,y in [(M(164,250),M(278,268)),(M(278,307),M(262,238))]:
    flat(ink,*[xy(complex(x,y)+unit(-.52*v)*complex(M(12.2,8)*cos(t),M(15,14)*sin(t))) for t in (k*pi/16 for k in range(32))])
   face(1j*((.54+.11*v)*f.slide-lift))
 if gaze_mode:
  if split:split('eyes')
  axis=gaze.target(gaze_mode,i,v*1.04,phase(a),.14*f.chin/7)
  if akimbo and 'lead' in sys.argv:
   axis=tuple(mix(x,y,ease((i-42)/5)) for x,y in zip(axis,gaze.target('B',0,v*1.04,phase(a),0)))
  for j,center in enumerate([M(139+294j,233+285j),M(253+278j,305+251j)]):
   pt=center+gaze.project(axis,v,j)-1j*f.chin
   if dance and dance.bow:pt-=62j*pitch
   flat(ink,*[xy(pt+unit(-.52*v)*complex(M(12.2,9)*cos(t),M(15,14)*sin(t))) for t in (k*pi/16 for k in range(32))])
  if pitch:deform=pitch_surface(192)
  flush(P[11]-a*head,a)
 if split:split(None)
 if dance is not None:
  deform=None
  dance.arms("front",P,A,flush)
  return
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
if __name__=='__main__':
 if '--head-parts' in sys.argv and orbit:
  from bake import preview_rows
  rows=preview_rows([clothing(projection(i,camera(i)),camera(i)) for i in range(48)],int(camera(0)))
 else:
  rows=[list(map(float,line.split())) for line in Path('orbit.dat' if orbit else 'dual.dat').read_text().splitlines()]
 assert len(rows)==(48 if orbit else 96)
 for n,row in enumerate(rows):
  v,i=divmod(n,48)
  if orbit and v:continue
  if 'test' in sys.argv and i not in (0,14,30):continue
  with open(('gaze%s-%02d.vg'%(gaze_mode,i) if gaze_mode else 'orbit-%02d.vg'%i) if orbit else 'view%d-%02d.vg'%(v,i),'w') as out:
   print(480,660,pen.paper,file=out)
   figure(camera(i) if orbit else v,i,row)
