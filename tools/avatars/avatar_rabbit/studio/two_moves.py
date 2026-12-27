"""Apply two new limb arrangements to the same 8-count upper-body track."""
import bpy
import json, math as m, os
from mathutils import Vector as V,Quaternion as Q
from pathlib import Path
os.chdir('avatar_rabbit-Final')
def smooth(x):
    t=max(0,min(1,x))
    return t*t*(3-2*t)
def down(v):
    return V((0,0,-1)).rotation_difference(v)
def at(k):return V(p[k][:3])
def rot(k):return Q(p[k][3:])
def put(k,x,q):p[k]=list(x)+list(q)
def solve(a,b,pole,lengths):
    d=b-a
    u=d.normalized()
    span=d.length
    l,r=lengths
    assert abs(l-r)<span<l+r,(frame,span)
    x=(span**2+l*l-r*r)/(2*span)
    return a+x*u+m.sqrt(l*l-x*x)*(pole-u*pole.dot(u)).normalized()
def arms(side,s,hips):
    pos=at('pelvis')
    hip=rot('pelvis')
    a=at('arm'+side)
    if hips:
        wrist=pos+hip@V((s*.785,-.175,.38))
        elbow=solve(a,wrist,hip@V((s,-.10,.05)),(.734,.707))
        hand=down(hip@V((-s*.12,-.075,-.19)))
    else:
        # Anchor the mitten to the lateral thigh, not the swinging pelvis.
        leg=rot('thigh'+side)
        lateral=(hip@V((s,0,0))).normalized()
        axis=leg@V((0,0,-1))
        normal=(lateral-axis*lateral.dot(axis)).normalized()
        seam=at('thigh'+side)+normal*.49+axis*.21
        wrist=a+(seam-a).normalized()*min(1.435,(seam-a).length)
        elbow=solve(a,wrist,hip@V((s*.48,1,0)),(.734,.707))
        from mathutils import Matrix
        # Glove's local +Y faces the leg, thumb points down the runway.
        hand=Matrix((normal.cross(axis).normalized(),-normal,-axis)).transposed().to_quaternion()
    put('arm'+side,a,down(elbow-a))
    put('fore'+side,elbow,down(wrist-elbow))
    put('palm'+side,wrist,hand)
def bow(t):
    # Fade in, stay folded for a full phrase, rise into the same loop pose.
    amount=smooth(t/1.2)*smooth((8-t)/1.2)
    origin=at('pelvis')
    old={k:(at(k),rot(k)) for k in p}
    # A03 supplies the lateral transfer and the delayed shoulder accent.
    def roll(limb):
        v=at(limb+'R')-at(limb+'L')
        return m.atan2(-v.z,v.x)
    pelvic=roll('thigh')
    pelvic*=abs(pelvic)/.182
    shoulder=roll('arm')
    def incline(angle):
        # Roll in camera space, independent of forward inclination.
        return Q((0,1,0),angle)@Q((1,0,0),1.01*amount)
    folded=incline(pelvic)
    origin.y=.01+.27*amount
    origin.z=0
    reach=[]
    for s,side in [(-1,'L'),(1,'R')]:
        v=at('shoe'+side)-origin-folded@V((s*.455,0,-.02))
        reach.append(v.z+m.sqrt(1.87995**2-v.x**2-v.y**2))
    origin.z=min(reach)
    put('pelvis',origin,folded)
    for k,parent,gain in [('lumbar','pelvis',.25),('thoracic','lumbar',.42),('body','thoracic',.6)]:
        pos=at(parent)+rot(parent)@old[parent][1].inverted()@(old[k][0]-old[parent][0])
        put(k,pos,incline(shoulder*gain))
    rel=rot('body')@old['body'][1].inverted()
    put('neck',at('body')+rel@(old['neck'][0]-old['body'][0]),Q())
    for side in 'LR':
        blade='scap'+side
        arm='arm'+side
        pivot=at('body')+rel@(old[blade][0]-old['body'][0])
        q=incline(1.24*shoulder)
        put(blade,pivot,q)
        put(arm,pivot+q@old[blade][1].inverted()@(old[arm][0]-old[blade][0]),q)
    for k in ['earL','earR']:
        rel=rot('neck')@old['neck'][1].inverted()
        put(k,at('neck')+rel@(old[k][0]-old['neck'][0]),rel@old[k][1])
    for s,side in [(-1,'L'),(1,'R')]:
        hip=origin+folded@V((.455*s,0,-.02))
        ankle=at('shoe'+side)
        knee=solve(hip,ankle,V((s*.12,-1,0)),(.884,.996))
        thigh=down(knee-hip)
        put('thigh'+side,hip,thigh)
        put('shaft'+side,hip+thigh@V((s*.092,.018,-.111)),thigh)
        put('shin'+side,knee,down(ankle-knee))
def shoe(s,t):
    y=tilt=arc=z=0
    lane=.315
    for i in range(0 if s<0 else 1,8,2):
        u=t-i
        v=smooth((u-.16)/.72)
        if 0<u<1:
            # Clear the planted shoe as the swing foot passes the centre line.
            arc=(.652 if i not in (0,7) else .36)*smooth((u-.07)/.39)*smooth((.935-u)/.39)
            z=.118*smooth((u-.14)/.31)*smooth((.88-u)/.38)
        lane+=((.315 if i>=6 else -.028)-lane)*v
        y+=(-1.10*min(i+1,7)-y)*v
        tilt+=.235*smooth((u+.10)/.44)*(1-smooth((u-.34)/.36))
        tilt-=.20*smooth((u-.65)/.27)*(1-smooth((u-.92)/.29))
    tilt*=smooth(t*4)*smooth((8-t)*4)
    yaw=Q((0,0,1),.036*s)
    q=yaw@Q((1,0,0),tilt)
    pivot=V((0,.258 if tilt<0 else -.486,0))
    x=s*(lane+arc)
    return V((x,y,0))+yaw@pivot+q@(V((0,.01,.334))-pivot)+V((0,0,z)),q
def stride(t):
    # Lead with the free hip. The heel trails through the upswing.
    phase=m.pi*t
    weight=smooth(t/.55)*smooth((8-t)/.65)
    yaw=-.36*m.cos(phase+.82)
    roll=.235*m.cos(phase-1.08)
    old={k:(at(k),rot(k)) for k in p}
    h=rot('pelvis').slerp(Q((0,0,1),yaw)@Q((0,1,0),roll)@Q((1,0,0),-.06+.035*m.sin(2*phase)),weight)
    put('pelvis',at('pelvis'),h)
    # Taper the turn through the spine, leaving shoulders and gaze free.
    delta=h@old['pelvis'][1].inverted()
    for k,parent,gain in [('lumbar','pelvis',.48),('thoracic','lumbar',.10),('body','thoracic',0)]:
        pos=at(parent)+rot(parent)@old[parent][1].inverted()@(old[k][0]-old[parent][0])
        put(k,pos,Q().slerp(delta,gain)@old[k][1])
    shift=at('body')-old['body'][0]
    for k in ('neck','earL','earR','armL','armR','scapL','scapR'):
        put(k,at(k)+shift,rot(k))
    x,y,z=at('pelvis')
    x+=weight*(.18*m.sin(phase+.49)-x)
    y-=1.10*(.5*t*t if t<1 else 7-.5*(8-t)**2 if t>7 else t-.5)
    feet={s:shoe(s,t) for s in (-1,1)}
    limit=[]
    for s,(ankle,q) in feet.items():
        v=ankle-V((x,y,0))-h@V((.455*s,0,-.02))
        limit.append(v.z+m.sqrt(1.88**2-v.x**2-v.y**2))
    # Move the spine as a unit to reach the floor at each transfer.
    offset=V((x,y,min(limit)-.003-.048*m.cos(m.pi*t)**2))-at('pelvis')
    for k in p:p[k][:3]=at(k)+offset
    for s,side in [(-1,'L'),(1,'R')]:
        a=at('pelvis')+h@V((.455*s,0,-.02))
        ankle,q=feet[s]
        knee=solve(a,ankle,V((s*.17,-1,0)),(.884,.996))
        thigh=down(knee-a)
        put('thigh'+side,a,thigh)
        put('shaft'+side,a+thigh@V((s*.092,.018,-.111)),thigh)
        put('shin'+side,knee,down(ankle-knee))
        put('shoe'+side,ankle,q)
        put('toe'+side,ankle+q@V((0,-.128,-.148)),q)
for label in ('akimbo','strut','bow'):
    parts=json.load(open('level3.json'))
    for frame,p in enumerate(parts):
        if label=='strut':stride(frame/12)
        if label=='bow':bow(frame/12)
        for s,side in [(-1,'L'),(1,'R')]:arms(side,s,label!='strut')
    json.dump(parts,open(label+'.json','w'))

parts=json.load(open('level2.json'))
for p in parts:arms('R',1,True)
json.dump(parts,open('twistHip.json','w'))

# A04: the planted left side leads both accents. Screen +X is her left.
def circle(t,reference):
    b=t%4
    # Two smoothly accelerated sweeps, followed by a long, quiet return.
    def ease(u):
        return .5-.5*m.cos(m.pi*max(0,min(1,u)))
    theta=m.radians(-55+150*ease(b)+150*ease(b-1)+60*ease((b-2)/2))
    accent=m.sin(m.pi*b)**2 if b<2 else 0
    bend=smooth((b-1.83)/1.09)*smooth((4-b)/.90)
    old={k:(at(k),rot(k)) for k in p}
    def ref(k):return Q(reference[k][3:])
    def link(k,parent,q):
        joint=old[parent][1].inverted()@(old[k][0]-old[parent][0])
        put(k,at(parent)+rot(parent)@joint,q)
    # Tilt only the spine, preserving the pelvis and the supporting foot.
    for k,parent,gain in [('lumbar','pelvis',.45),('thoracic','lumbar',.83),('body','thoracic',1)]:
        link(k,parent,Q((0,1,0),-.635*bend*gain)@ref(k))
    link('neck','body',Q((0,1,0),-.24*bend)@ref('neck'))
    for side in 'LR':
        link('ear'+side,'neck',rot('neck')@ref('neck').inverted()@ref('ear'+side))
        blade='scap'+side
        q=rot('body')@ref('body').inverted()@ref(blade)
        if side=='R':q=Q((0,1,0),.59*(1-accent))@q
        link(blade,'body',q)
        link('arm'+side,blade,q)
    # Both mittens travel as a pair. The elbows fold around the same target.
    center=at('body')+V((-.055,-.88,.16))
    pair=center+V((.38*m.cos(theta),-.045*m.sin(theta),.39*m.sin(theta)))
    for s,side in [(-1,'L'),(1,'R')]:
        a=at('arm'+side)
        wrist=pair+V((s*.200,-s*.048,0))
        elbow=solve(a,wrist,V((s*.46,.12,-1)),(.734,.707))
        fore=V((0,-1,0)).rotation_difference(wrist-elbow)@Q((1,0,0),-m.pi/2)
        put('arm'+side,a,down(elbow-a))
        put('fore'+side,elbow,fore)
        hand=Q((1,0,0),-m.pi/2)@Q((0,1,0),s*.34)@Q((0,0,1),s*1.85)
        put('palm'+side,wrist,hand)
        put('thumb'+side,wrist+hand@V((-s*.148,-.092,-.04))*.852,hand)
        p['thumb'+side].append(0)

source=json.load(open('circle-base.json'))
parts=[]
for frame in range(97):
    p={k:v[:] for k,v in source[12].items()}
    circle(frame/12,source[6])
    parts.append(p)
json.dump(parts,open('level4.json','w'))

# Keep the glove centres on a level line while the shoulder girdle bounces.
from mathutils import Matrix
for level in (5,):
    parts=json.load(open(f'level{level}.json'))
    for frame,p in enumerate(parts):
        phase=m.pi*frame/12
        for side,s in [('L',-1),('R',1)]:
            a=at('arm'+side)
            out=.98+.10*s*m.sin(phase)
            upper=V((s*m.sin(out),.08,-m.cos(out))).normalized()
            elbow=a+.734*upper
            z=(2.58-elbow.z)/(.707+.085)
            planar=V((-s*(.62+.18*s*m.cos(phase)), -1,0)).normalized()
            fore=planar*m.sqrt(1-z*z)+V((0,0,z))
            put('arm'+side,a,down(upper))
            put('fore'+side,elbow,down(fore))
            put('palm'+side,elbow+.707*fore,down(fore))
    json.dump(parts,open(f'level{level}.json','w'))
