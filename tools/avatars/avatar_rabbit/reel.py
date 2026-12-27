"""Project MuJoCo takes onto the 18-bone teacher rig, then draw both views."""
import io,json,struct,subprocess,sys
from pathlib import Path
from math import cos,sin,atan2,hypot,pi,floor
from cmath import phase
import dual as rig
from dual import xy,unit,mix
from make_parts import cap,flat,body,oval,line,send,white,ink
from extract import takes, clips
import hands

def arm_load(i,side):
 phase=2*pi*(i-20+(12 if side=='R' else 0))/24
 return phase,(1+cos(phase))*.5

def swing(frames,i,side,part,parent,lag):
 # Sample directions, not endpoints. Gravity carries the downstroke
 # through mid-swing, then the distal link trails the lifting shoulder.
 phase,load=arm_load(i,side)
 time=i-lag*load**2-.95*sin(phase)*load
 lo=floor(time)
 def bone(row):
  return [x-y for x,y in zip(row[part+side],row[parent+side])]
 a=bone(frames[lo%len(frames)])
 b=bone(frames[(lo+1)%len(frames)])
 d=[mix(x,y,time-lo) for x,y in zip(a,b)]
 length=hypot(*a)/hypot(*d)
 return [x*length for x in d]

def pitch_body(row):
 w,x,y,z=row['body'][3:]
 return max(0,2*(w*x+y*z))

class Pose:
 def __init__(self,clip,frames,i,v,depth_review=False):
  self.clip,self.v=clip,v
  # Freeze the history-dependent ear lag with the pose.
  if clip=='A13' and 6 <= i%24 <= 9:
   i=i-i%24+6
  r=frames[i]
  self.row=r
  yaw=1.04*v
  c,s=cos(yaw),sin(yaw)
  self.lock=(clip=='A11',clip in ('A02B','A11'))
  # Orthographic camera. The torso uses different rest lengths than the mesh.
  def point(key,rest,z0):
   x,y,z=r[key][:3]
   return rest+complex((x*c-y*s)*145,(z0-z)*140)
  def roll(key):
   w,x,y,z=r[key][3:]
   return atan2(2*(w*y+x*z),1-2*(x*x+y*y))
  hip=point('pelvis',203+664j,2.12)
  low=point('lumbar',203+592j,2.34)
  rib=point('body',196+478j,2.84)
  head=point('neck',195+381j,3.89)
  hr,lr,rr=map(roll,('pelvis','lumbar','body'))
  bow=max(0,2*r['body'][4]) if clip=='A11' else 0
  if bow:
   # Project the lumbar and rib joints about the pelvis. Preserve the
   # oblique silhouette, where depth is already visible along screen X.
   front=bow*(1-v)
   pitch=pitch_body(r)
   chest=hip+(rib-hip).real-1j*186*(r['body'][2]-r['pelvis'][2])/.72
   lumbar=hip+(low-hip).real-1j*72*(r['lumbar'][2]-r['pelvis'][2])/.225
   rib-=complex(0,24*bow)
   # Camera yaw only changes X. Keep the neck base on the thorax,
   # independent of the skull's forward travel over the shirt.
   head-=21*v*bow
   neck_base=head-60j*bow
   rr-=.34*v*bow
   lr-=.19*v*bow
   rib+=bow*(mix(hip,neck_base,.64)-rib)
   low+=bow*(mix(hip,neck_base,.34)-low)
   rib=mix(rib,chest,front)
   low=mix(low,lumbar,front)
   head+=24j*bow*pitch
  self.bow=bow
  self.twist=rig.ShirtTwist(r,v) if clip=='A07' else None
  self.turn=2*r['body'][6]
  self.face=rig.Frame(0,rig.src[0])
  self.face.slide=1
  self.face.chin=3+5*bow
  if bow:
   # The neck counter-rotates, leaving a small residual downward pitch.
   self.face.pitch=.18*pitch
   self.face.ear_pitch=.18*pitch_body(frames[(i-2)%len(frames)])
  tilt=-.08+roll('neck')+.43*hr
  if clip=='A14':tilt=roll('neck')  # Equal clearance on either shrug.
  if clip=='A07':
   # The neck quaternion is already world-space. Project its up vector
   # without adding pelvic roll a second time.
   w,x,y,z=r['neck'][3:]
   tilt=-.08+atan2(2*((w*y+x*z)*c-(y*z-w*x)*s),1-2*(x*x+y*y))
   # Anchor the collar on the shoulder girdle, not the moving chin.
   center=[(a+b)*.5 for a,b in zip(r['armL'],r['armR'])]
   pitch=atan2(r['body'][1]-r['neck'][1],r['neck'][2]-r['body'][2])
   girdle=rib+complex(((center[0]-r['body'][0])*c-(center[1]-r['body'][1])*s)*125,
                      (.59-center[2]+r['body'][2])*145-12)
   head=girdle+complex(((r['neck'][0]-center[0])*c-(r['neck'][1]-center[1])*s)*135,
                        -86+(.47-r['neck'][2]+center[2])*140+pitch*92)
   self.face.chin=3-24*pitch
  self.review=depth_review and clip=="A03-physics"
  if self.review:
   # One pitch cycle per alternating arm accent. The skull rotates
   # around the neck in profile, with vertical feature travel head-on.
   beat=2*pi*(i-9)/12
   pitch=.14*cos(beat)+.025*sin(2*beat)
   tilt+=s*pitch
   if v:
    self.face.chin-=100*c*pitch
   else:
    self.face.pitch=pitch*1.15
    self.face.ear_pitch=.16*cos(beat-.65)
  self.face.r=tilt
  shoulder=[];elbow=[];wrist=[];grip=[];ears=[]
  self.hand_offset=[]
  self.depth=[]
  self.cuff_front=[]
  for j,side in enumerate('LR'):
   sign=2*j-1
   k='arm'+side
   x,y,z=r[k][:3]
   dx=x-r['body'][0];dy=y-r['body'][1]
   sh=rib+complex(dx*(118-37*v)-dy*116*s,(3.43-z-(2.84-r['body'][2]))*125)
   if clip=='P8' and not v:
    # Uniform scale for the shoulder line keeps it parallel to the belt.
    midx=.5*(r['armL'][0]+r['armR'][0])
    midz=.5*(r['armL'][2]+r['armR'][2])
    sh+=complex((midx-r['body'][0])*(145-118),(z-midz)*(125-118))
   if clip=='A14' and not v:
    # Keep the shirt's shoulder width at rest. Project changes in the
    # clavicle's span at the same scale as the two arm segments.
    sh+=complex((dx-sign*.716)*(157-118),0)
   if clip=='A07':
    # Rotate both shoulders with the actual 3D shoulder line.
    sh=girdle+complex((x-center[0])*(118*c)-(y-center[1])*118*s,
                       (center[2]-z)*148)
   if bow:
    # Scapulae ride on the rotating rib cage. Retain the measured
    # difference in height of the two shoulder joints during each beat.
    projected=hip+complex(118*(x-r['pelvis'][0]),-145*(z-r['pelvis'][2]))
    # The shoulder sits on the back of the pitching rib cage. Its
    # posterior offset rotates up while the breastbone turns down.
    sh=mix(sh,projected-48j*pitch,front)
    sh+=front*pitch*(sign*22-72j)
   def joint(key):
    x,y,z=r[key+side][:3]
    return sh+complex(((x-r[k][0])*c-(y-r[k][1])*s)*157,(r[k][2]-z)*151)
   e=joint('fore')
   w=joint('palm')
   if clip=='A03':
    # Initiate the reversal at the shoulder, ahead of both links.
    _,load=arm_load(i,side)
    ahead=frames[(i+2)%len(frames)]
    sh-=125j*load*((ahead[k][2]-ahead['body'][2])-(z-r['body'][2]))
    def project(d):
     return complex((d[0]*c-d[1]*s)*157,-d[2]*151)
    e=sh+project(swing(frames,i,side,'fore','arm',1.35))
    w=e+project(swing(frames,i,side,'palm','fore',2.55))
   if self.review:
    # Use one projection for all three joints, relative to the neck.
    # The illustration's head and torso have different rest lengths.
    def camera(key):
     x,y,z=(a-b for a,b in zip(r[key],r['neck']))
     return head+complex((x*c-y*s)*157,12-z*151),x*s+y*c
    root,root_z=camera(k)
    tip,tip_z=camera('fore'+side)
    hand,_=camera('palm'+side)
    raised=rig.ease((490-hand.imag)/128)
    sh=mix(sh,root,raised)
    e=mix(e,tip,raised)
    w=mix(w,hand,raised)
    # Sample the proximal sleeve, not the hand, for collar occlusion.
    self.cuff_front.append(mix(root_z,tip_z,.25)<-.36*c)
   elif clip in ('A03','A03-physics'):
    # Keep the original cheek clearance.
    up=rig.ease((460-w.imag)/125)
    if clip=='A03-physics':
     # Cheat the elbow plane outward in front view to read the depth fold.
     w+=mix(sign*83,102-16*sign,v)*up
     e+=mix(sign*91,82-16*sign,v)*up
    else:
     w+=mix(sign*70,101,v)*up
     e+=v*up*33
   if clip=='A15' and j==0:
    # Project the anchored wrist in world space. Remove the difference
    # between shirt and arm scales progressively along the arm.
    pin=frames[0]['palmL']
    fixed=complex(195+157*(pin[0]*c-pin[1]*s),381+151*(3.89-pin[2]))
    e+=.5*(fixed-w)
    w=fixed
   projected=w-e
   if clip=='A05':
    # Lock the knuckles, not the wrist, to the horizontal beat line.
    y0=585+(2.61-r['palm'+side][2])*145
    w=complex(w.real,y0-22*sin(atan2(y0-e.imag,abs(w.real-e.real)+45)))
   self.hand_offset.append(unit(phase((w-e)/projected)) if clip=="A05" and abs(projected)>1 else 1)
   if self.lock[j]:
    w=hip+(complex(sign*(105-15*v)+20*v,-54))*unit(hr)
    if rig.contacts:
     w+=complex(*rig.contacts['waist'][v][j]['offset'])*unit(hr)*.96
    e=.5*(sh+w)+complex(sign*(94-19*v),-13+(r[k][2]-r['fore'+side][2]-.5)*73)
    if bow:
     # Keep the waist contact, but carry the elbow with the scapula.
     fore=r['fore'+side]
     projected=hip+complex(sign*193+40*(fore[0]-r['pelvis'][0]-sign*1.2),
                           -142*(fore[2]-r['pelvis'][2])-42*pitch)
     e=mix(e,projected,front)-front*pitch*70j
    grip.append(hr+(-.04 if not j else 0))
   else:
    # Avoid a half turn of the fist when a foreshortened forearm points at us.
    if self.review:
     # Preserve the forearm direction except when the wrist crosses
     # the elbow in projection. There the fist rolls toward the lens.
     d=w-e
     toward=1-rig.ease(abs(d)/95)
     # When seen edge-on both arms extend toward screen right.
     across=d.real if v else -sign*d.real
     grip.append(atan2(d.imag,across+72*toward))
    else:
     grip.append(atan2(w.imag-e.imag,abs(w.real-e.real)+45))
   shoulder.append(sh);elbow.append(e);wrist.append(w)
   self.depth.append((r['palm'+side][1]-r['body'][1])*c+dx*s)
   prev=frames[(i-3)%len(frames)]
   lag=prev['body'][5]-r['body'][5]
   bend=r['ear'+side][5]-r['neck'][5]
   ears.append((0,.5*(bend-frames[0]['ear'+side][5]+frames[0]['neck'][5])+lag))
  clav=[rib+t*16*unit(rr) for t in (-1,1)]
  if bow:
   for j in range(2):
    target=mix(neck_base,rib,.45)+((2*j-1)*71+4j)*unit(rr)
    shoulder[j]=mix(shoulder[j],target,bow*.62*v)
  # Fit the shirt opening between the shoulders before placing the head.
  socket=head
  if bow:
   socket=mix(neck_base if v else head,sum(shoulder)/2-104j*unit(rr*.4)+72j*pitch*front,front)
  if clip=='A14':socket=rib+complex(-1,-97)*unit(rr)
  if clip=='A07':socket=girdle-86j*unit(rr*.45)
  if self.review:
   # The collar rides on the thorax. The lower cervical arc initiates
   # each nod a frame before the skull and leans against shoulder roll.
   socket=rib+complex(-1,-97)*unit(rr)
   lead=.21*cos(beat+pi/6)
   lateral=mix((head-socket).real,-40*rr,.38)
   bend=atan2(lateral+49*s*sin(lead),48)
   bend=max(-.42,min(.42,bend))
   root=socket+42j*unit(rr)
   head=root-46j*unit(bend)+1j*(3+22*sin(lead))
  self.socket=socket
  collars=rig.neckline(socket,rib,shoulder,rr,v)
  if self.twist:
   collars=[(pos+self.twist(423,42)*rig.unit(rr),angle) for pos,angle in collars]
  self.keys=[(0,0),*((k,0) for k in clav),
    *((a-b,0) for a,b in zip(shoulder,clav)),
    *((a-b,0) for a,b in zip(elbow,shoulder)),
    *((a-b,t) for a,b,t in zip(wrist,elbow,grip)),
    *((pos-c,t) for (pos,t),c in zip(collars,clav)),
    (socket,tilt),(1j*(self.face.slide-self.face.chin),0),
    (hip,hr),((low-hip)/unit(hr),lr-hr),((rib-low)/unit(lr),rr-lr),*ears]

  self.keys=rig.clothing(self.keys,v,self.turn,bow,self.twist)
  # The shirt follows the base of the neck. The skull in front of it
  # retains the vertical travel of the original MuJoCo neck joint.
  if bow or clip in ('A07','A13','A14') or self.review:self.keys[11]=(head,tilt)

 def arms(self,layer,P,A,flush):
  for j in (1,0):
   sh,e,w=P[3+j],P[5+j],P[7+j]
   behind=self.depth[j]>.12 and not self.lock[j]
   # In profile, let the shirt occlude the entire far arm including the hand.
   if rig.contacts and self.v and j and self.lock[j]:behind=True
   if self.review:
    # Keep the far arm behind the face through the reversal.
    behind=self.v and j==1
   sleeve='back' if j or behind else 'shirt'
   fore='back' if behind else ('chest' if self.lock[j] else 'front')
   if self.review:
    sleeve='back' if behind else ('chest' if self.cuff_front[j] else 'shirt')
   if layer==sleeve:
    cap(xy(sh),xy(e),32,27,ink)
    flush()
   upper=sleeve if self.review else fore
   if layer not in (upper,fore):continue
   band=rig.LimbBand(sh,e,.52,158,29)
   monkey=self.clip in ('A03','A03-physics')
   if layer==upper:
    rig.pen.sleeve_shape(band)
    rig.pen.piping_shape(band)
    flush(band.center,band.axis)
    if monkey:
     rig.pen.upper_arm_shape(band)
     flush(band.center,band.axis)
   if layer!=fore:continue
   if monkey:
    oval(*xy(e),20,20,white)
    flush()
   cap(xy(e),xy(w),27,24,ink)
   flush()
   if not monkey:
    rig.pen.upper_arm_shape(band)
    flush(band.center,band.axis)
   else:
    # As the forearm turns toward the viewer its silhouette covers
    # the upper arm. Restore a continuous inner elbow when extended.
    d=e-sh
    z=w-e
    if abs(d)>1 and abs(z)>1:
     ax=d/abs(d)
     straight=rig.ease(((z/abs(z)/ax).real+.55)/1.35)
     join=rig.ease((abs(d)-34)/22)*(.5+.5*straight)
     if join>.01:
      cap((-min(24,band.reach*.7),0),(0,0),19*join,19*join,white)
      flush(e,ax)
   if not self.lock[j] and hasattr(self,'hand_paths'):
    contour,*creases=self.hand_paths[j]
    if self.soft:
     hands.soft_outline(contour,flat,ink,white)
    else:
     body(*contour)
    flush(w,self.hand_offset[j])
    cap(xy(e),xy(w),20,17,white)
    flush()
    for crease in creases:line(4.3,*crease)
    flush(w,self.hand_offset[j])
    continue
   if self.review:
    sign=1-2*j
    axis=complex((1 if self.v else sign)*A[7+j].real,A[7+j].imag)
    toward=1-rig.ease((abs(w-e)-14)/69)
    hands.monkey_fist(self.v,toward,body,line)
    paths=rig.pen.layer['paths']
    rig.begin()
    normal=1j*axis*sign
    # Bring the knuckle row over the wrist as the fist faces the camera.
    center=w-21*toward*axis
    rig.emit(paths[:1],center,axis,normal)
    # Union the rounded palm and forearm interiors before finger lines.
    # Narrowing this fill during foreshortening exposes the wrist seam.
    cap(xy(e),xy(w),20,17,white)
    flush()
    rig.emit(paths[1:],center,axis,normal)
    continue
   if self.lock[j]:
    if rig.contacts:
     rig.draw_contact(rig.contacts['waist'][self.v][j],e,w,A[7+j]*.96,flush)
     continue
    hands.draw(j,0,self.v,body,line,oval,white)
    parts=rig.pen.layer['paths'];rig.begin()
    rig.emit(parts[:1],w,A[7+j]*.96)
    cap(xy(e),xy(w),20,18,white);flush()
    rig.emit(parts[2:],w,A[7+j]*.96)
   else:
    if monkey:
     # When the forearm points at the lens the fist hides the wrist.
     # Keep its silhouette intact until the wrist clears the elbow.
     cap(xy(e),xy(w),20,17,white)
     flush()
    # Rounded knuckles and a folded thumb, mirrored in wrist space.
    sign=1-2*j
    axis=complex(sign*A[7+j].real,A[7+j].imag)
    normal=1j*axis*sign
    body((-12,-16),(4,-36,29,-33),(48,-33,50,-17),
         (58,-10,52,1),(54,14,43,17),(39,30,20,28),(-9,24,-12,-16))
    flush(w,axis,normal)
    if monkey:
     reach=rig.ease((abs(w-e)-24)/42)
     if reach>0:
      cap(xy(e),xy(w),20*reach,17*reach,white)
      flush()
    else:
     cap(xy(e),xy(w),20,17,white)
     flush()
    line(5,(17,-14),(28,-20,38,-7),(42,1,33,5))
    line(4,(33,5),(41,3,47,8))
    flush(w,axis,normal)

def render(clip,v,step,review=False):
 frames=json.loads((Path(__file__).parent/'takes'/(clip+'.json')).read_text())
 poses=[Pose(clip,frames,i,v,review) for i in range(96)]
 if '--d2' in sys.argv and not review and clip!='A11':
  study=json.loads(Path(f'anatomy/round/D2-{clip}-{v}.json').read_text())
  clip+='-D2'
  for pose,paths in zip(poses,study,strict=True):
   pose.hand_paths=paths
   pose.soft=True
 if review:clip="A03-depth"
 if review and ('--hands' in sys.argv or '--d2' in sys.argv):
  clip='A03-hands'
  style=next((arg[8:] for arg in sys.argv if arg.startswith('--round=')),None)
  if '--d2' in sys.argv:style='D2'
  path=Path(f'anatomy/hands{v}.json')
  if style:
   if not style.isalnum():raise ValueError(style)
   clip+='-'+style
   path=Path(f'anatomy/round/{style}-{v}.json')
  study=json.loads(path.read_text())
  for pose,paths in zip(poses,study,strict=True):
   pose.hand_paths=paths
   pose.soft=bool(style)
 if step==1:
  with open(clip+('-side' if v else '')+'.rig','wb') as dest:
   dest.write(struct.pack('<4sBBBB',b'B3R1',len(rig.parents),len(poses),24,v))
   dest.write(struct.pack('<22b',*rig.parents))
   for pose in poses:dest.write(struct.pack('<66h',*rig.quantize(pose.keys)))
 if '--head-parts' in sys.argv:
  from bake import preview_rows
  rows=preview_rows([p.keys for p in poses],v)
 else:
  text=rig.header+''.join(rig.pose_text(p.keys) for p in poses)
  rows=[list(map(float,line.split())) for line in subprocess.check_output(['./dual'],input=text,text=True).splitlines()]
 assert len(rows)==96
 rig.gaze_mode='C'
 rig.scale=.704 if poses[0].clip in ('A05','A07','A11') else .76
 rig.origin=240-195*rig.scale+1j*(81 if poses[0].clip=='A07' else 51)
 if clip=='A11':rig.origin-=v*44
 with open(clip+('-side' if v else '')+('-sample' if step>1 else '')+'.ppm','wb') as dest:
  with subprocess.Popen(['./ink'],stdin=subprocess.PIPE,stdout=dest,text=True) as proc:
   for i in range(step//2,96,step):
    rig.out=io.StringIO()
    print(480,660,rig.pen.paper,file=rig.out)
    rig.figure(v,i,rows[i],poses[i])
    proc.stdin.write(rig.out.getvalue()+'-1 -1 0 0\n')
  if proc.returncode:raise RuntimeError(clip)
if __name__=='__main__':
 names=[x for x in sys.argv[1:] if not x.startswith('--round=') and x not in ('--head-parts','--sample','--depth','--hands','--d2','--contacts')]
 if "--hands" in sys.argv and "--depth" not in sys.argv:raise SystemExit("--hands requires --depth")
 if "--depth" in sys.argv and names!=["A03-physics"]:raise SystemExit("--depth requires A03-physics")
 for name in names:
  if name not in clips:raise SystemExit('Unknown dance '+name)
 for clip in names or takes:
  if '--d2' in sys.argv and clip=='A03':clip='A03-physics'
  for view in (0,1):render(clip,view,12 if '--sample' in sys.argv else 1,'--depth' in sys.argv or ('--d2' in sys.argv and clip=='A03-physics'))
