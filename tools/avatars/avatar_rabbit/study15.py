"""Build optional A15 trials inside the retained avatar_rabbit rebuild staging tree."""
import os
import sys
import json
import struct
from math import sin,cos,pi
from pathlib import Path
import numpy as np

root=Path.cwd()
scene=root/'studio/avatar_rabbit-Final'
sys.path[:0]=[str(root),str(scene)]
from studio.pop import V,Q,x,y,z,isolation,arm
import run
os.chdir(root)
from bake import Pose,rig,encode
import portrait_parts as art
from hand_study import fingers,project

# In the studio L is image left (performer's right).
pairs=[
    ((-1.28,3.91),(1.28,3.91)),
    ((-1.28,3.15),(1.28,3.15)),
    ((-1.29,3.98),(.92,3.08)),
    ((-.92,3.08),(1.29,3.98)),
    ((-.29,3.13),(.29,3.13)),
    ((-.38,3.76),(1.14,3.34)),
]

def step(t):
    u=max(0,min(1,t))
    return u*u*(3-2*u)

def window(f,a,b,c,d):
    return step((f-a)/(b-a))-step((f-c)/(d-c))

def weight_shift(row,beat):
    # Cross low, settle over one foot, keep both ankle targets planted.
    load=sin(beat)
    hip=V((.31*load, .035, 2.02+.078*load**2))
    rot=Q(z,.135*sin(beat+.28))@Q(y,-.086*load)
    row['pelvis']=list(hip)+list(rot)
    for side,s in zip('LR',(-1,1)):
        start=hip+rot@V((s*.455,0,-.02))
        foot=V(row['shoe'+side][:3])
        d=foot-start
        u=d.normalized()
        along=(d.length_squared+.884**2-.996**2)/(2*d.length)
        pole=V((s*.16,-1,0))
        knee=start+along*u+(.884**2-along**2)**.5*(pole-u*u.dot(pole)).normalized()
        for key,a,b in [('thigh',start,knee),('shin',knee,foot)]:
            row[key+side]=list(a)+list(V((0,0,-1)).rotation_difference(b-a))


        # The welded shaft is the shin's parent in the MuJoCo model.
        q=Q(row['thigh'+side][3:])
        row['shaft'+side]=list(start+q@V((s*.092,.018,-.111)))+list(q)


def pulse(f):
    # At 24 Hz: preload, snap, short crest, release past neutral, settle.
    return (0.,-.07,-.15,1.,.82,.18,-.15,-.06,0.)[f+3] if -3<=f<=5 else 0.


def pose(f,frames,style,pair,hit=0):
    t=f*pi/48
    row=isolation(f if style in 'AB' else 0,frames)
    rock=Q()
    if style=='A':
        lean=.305*sin(2*t-.6)
        twist=.16*sin(t)
        pitch=.10*(1-cos(2*t))
    elif style=='B':
        lean=.13*cos(2*t)
        twist=.52*sin(2*t-.85)
        pitch=.13+.12*sin(2*t)
    elif style=='E':
        weight_shift(row,2*t)
        lean=.15*sin(2*t-.52)
        twist=.83*sin(2*t-.62)
        pitch=.08+.065*cos(4*t)
    elif style=='C':
        lean=twist=pitch=0
    else:
        # Roll about the heel line, toe pads lift on recoil.
        rock=Q(x,-.138*(.5-.5*cos(2*t)))
        pivot=V((0,.193,.08))
        for key,p in row.items():
            if key.startswith('toe'):continue
            row[key]=list(pivot+rock@(V(p[:3])-pivot))+list(rock@Q(p[3:]))
        lean=.065*sin(2*t)
        twist=0
        pitch=.055*sin(2*t)
    center=V(row['pelvis'][:3])
    rot=Q(row['pelvis'][3:])
    for key,length,k in [('lumbar',.225,.32),('thoracic',.22,.68),('body',.275,1)]:
        center+=rot@V((0,0,length))
        rot=rock@Q(z,k*twist)@Q(x,k*pitch)@Q(y,k*lean)
        row[key]=list(center)+list(rot)
    row['neck']=list(center+rot@V((0,0,1.06)))+list(
        Q(z,.28*twist)@Q(y,-.25*lean)@Q(x,.22*pitch))
    for j,side in enumerate('LR'):
        s=2*j-1
        u=f if j else 96-f
        free=window(u,0,12,17,32)
        lift=.12*sin(2*t+s)
        if style=='E':
            lift=-s*.14*sin(2*t-.62)
        swing=sin(pi*u/16)
        angle=free*(.55+.38*swing)
        fan=.65+.22*sin(2*t+s)
        low=free
        if style=='C':
            # String pulls one hinge at a time, with still frames between pulls.
            angle=1.08*window(u,1,5,23,27)
            low=window(u,6,11,17,22)
            lift=.43*(window(u,12,16,34,38)-window(u,41,45,52,56))
            fan=.55+1.35*window(u,23,28,46,50)
        kick=0.
        if hit:
            # Hit the pinned arm on 2 and 8, both on 4 and 6.
            for beat in (12,36,60,84):
                if (beat==12 and j) or (beat==84 and not j):
                    continue
                lag=3 if hit==3 and (beat,j) in ((36,1),(60,0)) else 0
                kick+=pulse(f-beat-lag)
                if hit>=2:
                    lift+=.135*pulse(f-beat-lag-1)
        px,pz=pair[j]
        pin=V((px,(-1.08 if abs(px)<.95 else -.85) if style!='D' else -.61,pz))
        if style=='E':
            pin.y=-1.16 if abs(px)<.95 else -.88
        goal=center+rot@V((s*(1.04+.22*swing),-.81,.13+.17*swing))
        target=pin.lerp(goal,low)
        pivot=center+rot@V((s*.245,0,.57))
        blade=rot@Q(y,-s*lift)
        axis=blade@V((s,0,0))
        delta=target-pivot
        # Protract the clavicle before the elbow hits its extension limit.
        need=(delta-axis*.473).length
        steer=.12+.75*step((need-1.20)/.58)
        blade=axis.rotation_difference(delta).slerp(Q(),1-steer)@blade
        a=pivot+blade@V((s*.473,0,0))
        row['scap'+side]=list(pivot)+list(blade)
        # Swivel around the shoulder-to-wrist line, keeping both link lengths.
        pole=V((s*fan,.16,-1))
        if kick:
            pole=Q(target-a,s*.32*kick)@pole
        arm(row,side,a,target,pole)
        row['palm'+side][3:]=list(Q(y,s*(.24+angle))@Q(x,pi-.32))
        yield j,low,angle,target,(a-target).length
    yield row

def puppet(f,frames,kind):
    """Four two-beat pulls, or a single eight-beat shutdown."""
    row=isolation(0,frames)
    def gate(a,b,c,d):
        return window(f,a,b,c,d)
    neck=lean=0
    if kind=='d':
        # Translate past the same two marks as E5, pausing between joints.
        load=gate(3,12,24,34)-gate(36,45,59,69)+.54*gate(72,78,84,93)
        weight_shift(row,1.32*load)
        lean=.23*(gate(15,20,27,31)-gate(49,54,63,68))
        neck=.22*(gate(0,5,16,20)-gate(29,34,48,53))
    elif kind=='e':
        lean=-.20*gate(20,34,63,79)
        neck=-.36*gate(5,13,78,88)
    else:
        lean=.10*(gate(4,11,18,24)-gate(28,35,42,48))
        neck=.27*(gate(9,15,21,26)-gate(33,39,45,50))
        if kind=='c':
            neck+=.32*gate(55,58,71,74)-.13*gate(74,76,78,81)
    center=V(row['pelvis'][:3])
    rot=Q(row['pelvis'][3:])
    for key,length,k in [('lumbar',.225,.32),('thoracic',.22,.68),('body',.275,1)]:
        center+=rot@V((0,0,length))
        rot=Q(y,k*lean)
        row[key]=list(center)+list(rot)
    row['neck']=list(center+rot@V((0,0,1.06)))+list(Q(y,neck))
    for j,side in enumerate('LR'):
        s=2*j-1
        u=f-24*j
        def pull(a,b,c,d):
            return window(u,a,b,c,d)+window(f,50+4*j+a,50+4*j+b,59+c,59+d)
        if kind=='a':
            lift=.47*pull(1,6,15,20)
            upper=.49+1.15*pull(3,10,16,23)
            fore=2.17+.57*pull(6,12,16,22)-1.07*pull(13,17,19,24)
            hand=2.29+.51*pull(9,14,18,24)
        elif kind=='b':
            lift=.43*pull(1,4,18,21)
            upper=.55+.93*pull(6,9,18,21)
            fore=1.87-1.49*pull(11,14,20,23)
            hand=1.96-1.88*pull(15,17,21,24)
        elif kind=='c':
            snag=pull(7,9,12,15)
            lift=.46*pull(1,5,17,22)
            upper=.52+.63*pull(3,7,17,20)+.52*pull(12,14,16,19)
            fore=2.1-.9*snag-1.61*pull(14,17,20,23)
            hand=2.3-.42*snag-1.9*pull(17,19,21,24)
        elif kind=='e':
            lift=.12-.47*gate(14,21,68,76)
            upper=1.07-.61*gate(23,30,58,66)
            fore=.43+1.85*gate(28,36,51,59)
            hand=.10+2.43*gate(32,40,44,52)
        else:
            lift=.34*window(f,20+23*j,24+23*j,29+23*j,32+23*j)
        pivot=center+rot@V((s*.245,0,.57))
        blade=rot@Q(y,-s*lift)
        row['scap'+side]=list(pivot)+list(blade)
        shoulder=pivot+blade@V((s*.473,0,0))
        if kind=='d':
            pin=V((s*.29,-1.02,3.13))
            arm(row,side,shoulder,pin,V((s*.69,.16,-1)))
            row['palm'+side][3:]=list(Q(y,s*.24)@Q(x,pi-.32))
            yield j,0,0,pin,(pin-shoulder).length
            continue
        # Projected angles measured from down for upper arm and up for forearm.
        a=Q(x,-.19)@Q(y,-s*upper)
        b=Q(y,s*fore)@Q(x,pi+.49)
        elbow=shoulder+a@V((0,0,-.734))
        wrist=elbow+b@V((0,0,-.707))
        row['arm'+side]=list(shoulder)+list(a)
        row['fore'+side]=list(elbow)+list(b)
        # Keep the trailing hand on the same side of the elbow plane.
        hand=fore+max(-.84,min(.84,hand-fore))
        row['palm'+side]=list(wrist)+list(Q(y,s*hand)@Q(x,pi+.32))
        yield j,1,hand-.24,wrist,None
    yield row


def support(kind,f):
    # PD natural frequencies. Soften support before the target descends.
    if kind in DRIVES:
        yield 'neck',175
        return
    for j,side in enumerate('LR'):
        if kind=='a':
            loose=window(f-24*j,13,15,21,26)+window(f,72,74,80,85)
            for link,w in [('scap',25),('arm',12),('fore',10),('palm',24)]:
                yield link+side,75+(w-75)*loose
        elif kind=='e':
            for link,start,end in [('scap',12,68),('arm',21,58),('fore',26,51),('palm',30,44)]:
                yield link+side,75-(46 if link=='palm' else 64)*window(f,start,start+2,end,end+5)
    if kind=='e':
        yield 'neck',75-60*window(f,3,6,78,82)


# Wrist marks (screen X, height) on a single vertical plane. At 120 bpm
# each hand spends one beat travelling and the next supporting the body.
WALL = {
    'W1': (((-1.23,3.13),(-1.23,3.96),(-.48,3.96),(-.48,3.13)),
           ((1.23,3.13),(1.23,3.96),(.48,3.96),(.48,3.13))),
    'W2': (((-.33,3.16),(-1.25,3.94),(-1.34,3.12),(-.54,3.78)),
           ((1.26,3.94),(.36,3.12),(.61,3.79),(1.34,3.10))),
    'W3': (((-1.32,3.4),(-.72,3.83),(.04,3.31),(-.66,3.04)),
           ((.04,3.12),(.82,3.44),(1.32,3.85),(.71,3.91))),
}


WALL['W3a']=(((-1.30,3.10),(-.26,3.88)),((.32,3.04),(1.30,3.86)))
WALL['W3b']=WALL['W3']


def wall_cue(name,f,j):
    if name=='W3a':
        n,u=divmod((f-24*j)%96,48)
        # Peel, swing the elbow with the wrist parked, then ratchet across.
        free=window(u,0,3,16,18)
        elbow=window(u,4,6,14,16)
        shrug=window(u,7,9,15,18)
        travel=.45*step((u-10)/2)+.55*step((u-14)/2)
        height=step((u-7)/3)
        angle=.89*window(u,0,3,12,15)
    elif name=='W3b':
        n,u=divmod((f-16*j)%96,24)
        if not j:
            free=window(u,0,2,12,14)
            elbow=window(u,3,5,10,12)
            shrug=window(u,6,8,12,14)
            travel=.52*step((u-5)/2)+.48*step((u-10)/2)
            height=step((u-8)/2)
            angle=.8*window(u,0,2,9,11)
        else:
            free=window(u,0,2,5,7)
            elbow=window(u,0,2,4,6)
            shrug=window(u,2,4,5,7)
            travel=height=step((u-2)/3)
            angle=.48*window(u,0,2,4,6)
    else:
        n,u=divmod((f-12*j)%96,24)
        free=peel(u)
        elbow=window(u,1,4,6,10)
        shrug=window(u,2,5,6,10)
        travel=height=step((u-3)/5)
        angle=.49*window(u,0,3,6,10)
    marks=WALL[name][j]
    a,h=marks[n]
    b,k=marks[(n+1)%len(marks)]
    dip=.17*window(u,0,3,5,9) if name not in ('W3a','W3b') else .12*free
    return a+(b-a)*travel,h+(k-h)*height-dip,free,elbow,shrug,angle


def peel(t):
    return window(t,0,3,7,10)


def wall(f,frames,name):
    row=isolation(0,frames)
    beat,t=divmod(f,12)
    # W3 walks sideways along the wall. Follow each palm after contact.
    loads=((-1,1,-1,1,-1,1,-1,1) if name!='W3' else
           (-1,-.55,0,.55,1,.55,0,-.55))
    load=loads[beat-1]+(loads[beat]-loads[beat-1])*step(t/4)
    if name=='W3a':
        n,u=divmod(f,24)
        levels=(-1.,0.,1.,0.)
        load=levels[n]+(levels[(n+1)%4]-levels[n])*step((u-19)/3)
    elif name=='W3b':
        n,u=divmod(f,24)
        levels=(-1.,0.,1.,0.)
        load=levels[n]+(levels[(n+1)%4]-levels[n])*step((u-13)/3)
    weight_shift(row,load*(1.04 if name.startswith('W3') else .44))
    lean=.125*load
    center=V(row['pelvis'][:3])
    rot=Q(row['pelvis'][3:])
    for key,length,k in [('lumbar',.225,.32),('thoracic',.22,.68),('body',.275,1)]:
        center+=rot@V((0,0,length))
        rot=Q(y,k*lean)
        row[key]=list(center)+list(rot)
    row['neck']=list(center+rot@V((0,0,1.06)))+list(Q(y,-.16*load))
    for j,side in enumerate('LR'):
        s=2*j-1
        px,pz,free,elbow,shrug,angle=wall_cue(name,f,j)
        target=V((px,-1.04+.32*free,pz))
        lift=.34*shrug+.09*(pz-3.45)
        pivot=center+rot@V((s*.245,0,.57))
        blade=rot@Q(y,-s*lift)
        axis=blade@V((s,0,0))
        delta=target-pivot
        steer=.08+.65*step(((delta-axis*.473).length-1.14)/.53)
        blade=axis.rotation_difference(delta).slerp(Q(),1-steer)@blade
        shoulder=pivot+blade@V((s*.473,0,0))
        row['scap'+side]=list(pivot)+list(blade)
        fan=.60+.90*elbow
        pole=V((s*fan,.12,-1))
        if name in ('W3a','W3b'):
            pole=Q(target-shoulder,s*.58*elbow)@pole
        arm(row,side,shoulder,target,pole)
        row['palm'+side][3:]=list(Q(y,s*(.24+angle))@Q(x,pi-.86*free))
        yield j,free,angle,target,(shoulder-target).length
    yield row


PERIOD={'L8':48,'L12':72,'P8':48}
DRIVES=('M1','M2','M3',*PERIOD)


def travel(name,t,n):
    u=max(0,min(1,t/n))
    if name=='M2':
        return 1-(1-u)**2.7
    if name=='M3':
        # A pawl advances a tooth, then rests for one frame.
        return min(1,((t+1)//2)/((n+1)//2)) if t>0 else 0
    return u


def release(name,t):
    return travel(name,t,2)-travel(name,t-16,2)


def hinge(base,mark,sign):
    # Both endpoints use the same hinge: local -X bends the forearm.
    from mathutils import Matrix
    temp={}
    arm(temp,'L',base,mark,V((sign*.73,-.28,-1)))
    elbow=V(temp['foreL'][:3])
    upper=(elbow-base).normalized()
    distal=(mark-elbow).normalized()
    axis=distal.cross(upper).normalized()
    basis=Matrix((axis,(-upper).cross(axis),-upper)).transposed()
    return basis.to_quaternion(),upper.angle(distal)


def machine(f,frames,name):
    period=PERIOD.get(name,24)
    beat,t=divmod(f,period)
    row=isolation(0,frames)
    levels=(-1.,0.,1.,0.)
    start,end=levels[beat],levels[(beat+1)%4]
    def move(a,b):
        return travel(name,t-a,b-a)
    # Keep the 18-frame arm phrase intact. The body takes the next beats.
    direction=end-start
    load=start+direction*move(19,22)
    turn=start+direction*move(22,24)
    lean=.09*load
    bend=shrug=0
    parallel=name=='P8'
    if parallel:
        load=start+direction*move(21,36)
        turn=start+direction*move(39,45)
    elif period>24:
        long=period==72
        load=start+direction*move(21,30 if long else 27)
        # Fold at the waist while transferring weight. Unfold in a separate
        # stroke, moving the ribs across the planted palms.
        counter=move(21,30 if long else 27)-move(34 if long else 29,42 if long else 35)
        bend=-.37*direction*counter
        lean=.09*load+bend
        if long:
            # Two independently driven shoulder blades under a stationary head.
            shrug=direction*.39*(move(44,48)-move(50,54)-move(54,57)+move(58,61))
        turn=start+direction*(move(63,69) if long else move(39,45))
    weight_shift(row,load*.82)
    if parallel:
        # Match the projected hip axis, including foreshortening from yaw.
        pelvis=Q(row['pelvis'][3:])
        axis=pelvis@V(x)
        roll=np.arctan2(-axis.z,axis.x)
        # Offset the base of the ribs so the shoulder midpoint follows the hips.
        lower=np.arcsin(-(.225*(pelvis@V(z)).x+.57*sin(roll))/.495)
    center=V(row['pelvis'][:3])
    rot=Q(row['pelvis'][3:])
    for key,length,k in [('lumbar',.225,.32),('thoracic',.22,.68),('body',.275,1)]:
        center+=rot@V((0,0,length))
        rot=Q(y,(roll if key=='body' else lower) if parallel else k*lean)
        row[key]=list(center)+list(rot)
    # Hold the head level until the torso is latched.
    row['neck']=list(center+rot@V((0,0,1.06)))+list(Q(y,-.27*turn))
    for j,side in enumerate('LR'):
        s=2*j-1
        n=((beat-j)%4)//2
        marks=WALL['W3a'][j]
        def pin(i):
            px,pz=marks[i]
            return V((px,-1.04,pz))
        pivot=center+rot@V((s*.245,0,.57))
        blade=rot@Q(y,shrug)@Q(z,-s*(.42 if parallel else .29))
        active=beat%2==j
        mark=pin(n if active and t<16 else 1-n)
        if period>24 and t>=19 and not parallel:
            axis=blade@V((s,0,0))
            delta=mark-pivot
            protract=.42*step(((delta-axis*.473).length-1.34)/.19)
            blade=axis.rotation_difference(delta).slerp(Q(),1-protract)@blade
        base=pivot+blade@V((s*.473,0,0))
        row['scap'+side]=list(pivot)+list(blade)
        flat=Q(y,s*.24)@Q(x,pi)
        if active and t<19:
            a,lo=hinge(base,pin(n),s)
            b,hi=hinge(base,pin(1-n),s)
            fold=max(lo,hi)+.30
            upper=a.slerp(b,move(7,12))
            bend=lo+(fold-lo)*move(3,6)+(hi-fold)*move(13,16)
            wrist0=(a@Q(x,-lo)).inverted()@flat
            wrist1=(b@Q(x,-hi)).inverted()@flat
            carried=wrist0.slerp(wrist1,.5)@Q(y,s*.55)
            wrist=wrist0.slerp(carried,move(0,2)).slerp(wrist1,move(16,18))
            free=release(name,t)
        else:
            upper,bend=hinge(base,mark,s)
            wrist=(upper@Q(x,-bend)).inverted()@flat
            free=0
        fore=upper@Q(x,-bend)
        elbow=base+upper@V((0,0,-.734))
        palm=elbow+fore@V((0,0,-.707))
        row['arm'+side]=list(base)+list(upper)
        row['fore'+side]=list(elbow)+list(fore)
        row['palm'+side]=list(palm)+list(fore@wrist)
        yield j,free,0,mark,(palm-base).length
    yield row


def check_machine(states,data,period):
    model=run.model
    delta=np.empty(model.nv)
    for f,row in enumerate(data):
        if min(row['palm'+s][1] for s in 'LR') < -1.044:
            raise ValueError(f'Wrist beyond wall at {f}')
        if f%period>=19:
            continue  # Both arms compensate for the base moving under them.
        run.mj.mj_differentiatePos(model,delta,1,states[f],states[f+1])
        side='LR'[(f//period)%2]
        moving=0
        for key in ('arm','fore','palm'):
            i=model.joint(key+side).dofadr[0]
            moving+=int(np.linalg.norm(delta[i:i+3])>pi/180)
        if moving>1:
            raise ValueError(f'Overlapping drives at {f}')


def wall_parts(studies):
    codes=bytearray()
    for name,_,_ in studies:
        period=PERIOD.get(name,24)
        for f in range(4*period):
            for j in range(2):
                amount=(release(name,f%period) if (f//period)%2==j else 0) if name in DRIVES else wall_cue(name,f,j)[2]
                codes.append(100+j+2*round(4*amount))
    for i in range(5):
        amount=i/4
        chains=fingers(.39*amount)
        for ray,spread in zip(chains[:4],(.12,.04,-.04,-.12)):
            ray[2:,0]+=spread*(1-amount)*(ray[2:,2]-ray[1,2])
        c,s=cos(.24),sin(.24)
        a,b=cos(.86*amount),sin(.86*amount)
        axes=np.array([[c,-s*b,-s*a],[-s,-c*b,-c*a],[0,a,-b]])
        for j in range(2):
            art.hand(project(chains,axes,articulated=True))
            axes[0]*=-1
    return codes


def snap(z):
    return complex(round(z.real*16),round(z.imag*16))/16

def build(name,pair,frames,out,hit=0):
    dest=out/name
    dest.mkdir(exist_ok=True)
    kind=name[-1] if name.startswith('F2') else None
    rows=[]; controls=[]
    period=PERIOD.get(name,24)
    for i in range(4*period):
        if name in DRIVES:
            *hands,row=machine(i,frames,name)
        elif name in WALL:
            *hands,row=wall(i,frames,name)
        elif kind:
            *hands,row=puppet(i,frames,kind)
        else:
            *hands,row=pose(i,frames,name[0],pair,hit)
        rows.append(row)
        controls.append(hands)
    os.chdir(dest)
    try:
        if name=='P8':
            Path('level15.json').write_text(json.dumps(rows+[rows[0]]))
        metrics=run.simulate('level15',rows+[rows[0]],None,dual_pin=name[0]=='E' or kind=='d' or name in WALL or name in DRIVES,
                     support=(lambda f:support(kind or name,f)) if kind in ('a','e') or name in DRIVES else None)
        if name=='P8':
            Path('level15-metrics.json').write_text(json.dumps(metrics))
        if name[0]=='E':
            loads=np.loadtxt('level15-forces.csv',delimiter=',')
            if loads.min()<=0 or min(loads[12,1]/loads[12,0],loads[36,0]/loads[36,1])<2:
                raise ValueError(name+' lost contact or incomplete weight shift')
        data=json.loads(Path('level15-baked.json').read_text())
    finally:
        os.chdir(root)
    if name in DRIVES:
        check_machine(np.load(dest/'level15.npy'),data,period)
    if name in WALL:
        depths=np.array([[r['palm'+side][1] for side in 'LR'] for r in data])
        contact=abs(depths+1.04)<.004
        arrivals=contact & ~np.roll(contact,1,axis=0)
        if not contact.any(axis=1).all() or not (arrivals.sum(axis=0)==len(WALL[name][0])).all():
            raise ValueError(name+' must hold one mark and replant each hand on cue')
    track=[]; error=[]; lengths=[]
    for i,hands in enumerate(controls):
        clip='A07' if name[0]=='E' else 'transfer'
        p=Pose('P8' if name=='P8' else clip,data,i,0)
        for j,low,angle,target,length in hands:
            if length is not None:
                lengths.append(length)
            if length is None or name in DRIVES:
                q=Q(data[i]['palm'+'LR'[j]][3:])
                tip=q@V((0,0,-1))
                angle=np.arctan2((2*j-1)*tip.x,tip.z)-.24
            palm=V(data[i]['palm'+'LR'[j]][:3])
            if not low:
                error.append((target-palm).length*250)
            else:
                target=palm
            pos=snap(complex(195+157*target.x,381+151*(3.89-target.z)))
            a,b,e,w=[p.keys[k+j][0] for k in (1,3,5,7)]
            e+=.5*(pos-a-b-e-w)
            p.keys[5+j]=(e,0)
            p.keys[7+j]=(pos-snap(a)-snap(b)-snap(e),(2*j-1)*angle)
        track.append(p.keys)
    if lengths:
        print(name,'reach %.3f..%.3f drift %.2f mm'%(min(lengths),max(lengths),max(error)),flush=True)
    if lengths and (min(lengths)<.51 or max(lengths)>1.42 or max(error)>1):
        raise ValueError(name+" exceeds reach or 1 mm hold tolerance")
    if name=='P8':
        # The release uses one clock and interpolates through the midpoint.
        clip=encode(track,0,False,False,True)
        (out/'A15.rig').write_bytes(struct.pack('<H',len(clip))+clip)
    # Keep the SD reader's 96-sample records and cue table aligned.
    result=bytearray()
    for i in range(0,len(track),96):
        clip=encode(track[i:i+96],0,False,False,True)
        result.extend(struct.pack('<H',len(clip))+clip)
    return result

if __name__=='__main__':
    frames=json.loads((scene/'level2.json').read_text())
    styles='E' if '--twist' in sys.argv else 'ABCD'
    studies=[(style+str(i),pair,0) for style in styles for i,pair in enumerate(pairs,1)]
    out=root/('twist' if styles=='E' else 'many')
    if '--arm-hit' in sys.argv:
        studies=[('E5'+suffix,pairs[4],i) for i,suffix in enumerate(('', 'a','b','c'))]
        out=root/'arm-hit'
    if '--puppet' in sys.argv:
        studies=[('F2'+suffix,None,0) for suffix in 'abcde']
        out=root/'puppet'
    if '--wall' in sys.argv:
        studies=[(name,None,0) for name in ("W1","W2","W3")]
        out=root/'wall'
    if '--clockwork' in sys.argv:
        studies=[(name,None,0) for name in ('W3','W3a','W3b')]
        out=root/'clockwork'
    if '--machine' in sys.argv:
        studies=[(name,None,0) for name in ('W3a','M1','M2','M3')]
        out=root/'machine'
    if '--long' in sys.argv:
        studies=[(name,None,0) for name in ('M1','L8','L12')]
        out=root/'long'
    if '--parallel' in sys.argv:
        studies=[('P8',None,0)]
        out=root/'parallel'
    out.mkdir(exist_ok=True)
    layers=root/'base'
    if not layers.exists():
        layers=root/'examples/zclaw/avatar/layers'
    rig.origin,rig.scale,rig.orbit=0j,1,True
    rig.akimbo=False
    rig.deform=None
    rig.gaze_mode='B'
    tracks=bytearray((layers/'avatar_rabbit.rig').read_bytes())
    for name,pair,hit in studies:
        tracks.extend(build(name,pair,frames,out,hit))
    (out/'avatar_rabbit.rig').write_bytes(tracks)
    if '--wall' in sys.argv or '--clockwork' in sys.argv or '--machine' in sys.argv or '--long' in sys.argv or '--parallel' in sys.argv:
        codes=wall_parts(studies)
        if '--parallel' in sys.argv:
            (out/'A15.cues').write_bytes(codes)
            (out/'A15.sprites').write_bytes(art.pack)
        (out/'avatar_rabbit.parts').write_bytes((layers/'avatar_rabbit.parts').read_bytes()+codes+art.pack)
        sys.exit(0)
    c,s=cos(.24),sin(.24)
    a,b=cos(.32),sin(.32)
    axes=np.array([[c,-s*b,-s*a],[-s,-c*b,-c*a],[0,a,-b]])
    chains=fingers(0.)
    for ray,spread in zip(chains[:4],(.12,.04,-.04,-.12)):
        ray[2:,0]+=spread*(ray[2:,2]-ray[1,2])
    for j in range(2):
        art.hand(project(chains,axes,articulated=True))
        axes[0]*=-1
    (out/'avatar_rabbit.parts').write_bytes((layers/'avatar_rabbit.parts').read_bytes()+bytes([100,101])*96*len(studies)+art.pack)
