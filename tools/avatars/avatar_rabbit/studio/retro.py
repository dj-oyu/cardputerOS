# 8 counts at 120 BPM, in the teacher model's native units. -Y is forward.
exec(open('teacher.py',encoding='utf8').read().split('# Export evaluated')[0])
def Q(v):return Euler(v).to_quaternion()
def setpose(o,q):
    o.rotation_mode='QUATERNION';o.rotation_quaternion=q
def E(x):
    x=max(0,min(1,x));return x*x*(3-2*x)
def mix(a,b,u):return a+(b-a)*u
def accents(beat,vals):
    i=int(beat)%len(vals)
    return mix(vals[i],vals[(i+1)%len(vals)],E(beat%1))
def foot(x,y,z=0,tilt=0,yaw=0):
    # Rotate about a fixed heel or toe rather than the ankle.
    pivot=Vector((0,.258 if tilt<0 else -.486,0))
    turn=Q((0,0,yaw));rot=turn@Q((tilt,0,0))
    return Vector((x,y,z))+turn@pivot-rot@pivot,rot
def gait(a,s):
    # From double support, peel the rear shoe off the toe; land on heel.
    y=0;tilt=0;up=0
    for i in range(0 if s<0 else 1,6,2):
        u=a-i
        y=mix(y,-.52*min(i+1,5),E((u-.10)/.81))
        if -.18<u<1.21:
            tilt+=.37*E((u+.18)/.52)*(1-E((u-.34)/.36))
            tilt-=.20*E((u-.65)/.27)*(1-E((u-.92)/.29))
            up=.085*sin(pi*max(0,min(1,(u-.1)/.81)))**2
    return foot(.43*s,y,up,tilt*E(a*4)*E((6-a)*4),-.12*s)
def boxstep(b,s):
    # Forward-side-close, hold, back-side-close, hold. Left leads.
    u=b%1;i=int(b)%8
    A=(-.68,.36);B=(.04,.36);C=(-.68,-.36);D=(.68,-.36);F=(-.04,-.36)
    path=[A,C,C,F,F,F,A,A,A] if s<0 else [B,B,D,D,D,(.68,.36),(.68,.36),B,B]
    a,z=path[i:i+2]
    v=E((u-.06)/.82)
    k=sin(pi*v) if a!=z else 0
    return foot(mix(a[0],z[0],v),mix(a[1],z[1],v),.132*k,.095*sin(2*pi*v)*k,-s*.07)
def build(L,b,sample=False):
    walking=L==0
    p=b*pi
    snap=lambda v:sin(1.38*sin(v))/sin(1.38)
    sway=snap(p);beat=sin(p)**2
    twist=sin(p-.36)
    if L==3:sway=sin(p)
    stride=0;jump=0;travel=0
    if walking:
        a=min(6,max(0,b-2))
        stride=E(a)*E(6-a)
        travel=-.52*(a-.5 if 1<=a<=5 else .5*a*a if a<1 else 5-.5*(6-a)**2)
        sway=sin(pi*a)*stride
        beat=sin(pi*a)**2
        twist=cos(pi*a)*stride
    if L==5:
        sway=accents(b,[.9,-1,1,-.8,-.9,1,-1,.8])
        twist=sin(p/2)
    if L==4:
        sway=snap(p/2);twist=sin(p/2-.3)
    if L==6:sway=sin(p/2)
    if L==7:
        jump=sum(max(0,1-((b-x)/.43)**2)**2 for x in [3.52,7.52])
        sway*=1-jump
    feet={}
    for s in (-1,1):
        if walking:feet[s]=gait(a,s)
        elif L==5:feet[s]=boxstep(b,s)
        else:
            k=max(0,-s*sway)**2
            x=.43*s;y=z=tilt=0;toe=-s*.12
            if L==4:
                x+=.31*s*k;y-=.10*k;z=.112*k*cos(p/2)**2;tilt=.28*k
            if L==6:
                # A slow knee lift and two quick, forward heel flicks.
                flick=k*(.5-.5*cos(2*p))
                z=.34*k+.17*flick;y=-.27*k-.49*flick
                tilt=.28*k-.68*flick;toe-=s*.25*k
            if L==7:
                kick=k*(.5+.5*cos(p/2))*(1-jump)
                z=.42*jump+.23*kick;y=-.49*kick
                tilt=-.22*kick+.14*jump
                x+=s*(.19*kick+.21*jump)
            feet[s]=foot(x,y,z,tilt,toe)
    if L==5:
        travel=(feet[-1][0].y+feet[1][0].y)*.5
    center=sum(f[0].x for f in feet.values())*.5
    # Each flank contracts independently. Slow release lets the two pulls overlap.
    def excitation(dt):
        t=b-dt
        if walking:
            u=max(0,min(6,t-2))
            return sin(pi*u+.16)*E(u)*E(6-u)
        if L==5:return accents(t%8,[.9,-1,1,-.8,-.9,1,-1,.8])
        if L==4:return sin(pi*t/2+.14)
        if L==6:return sin(pi*t/2+.13)
        return sin(pi*t+.20)
    def tendon(s):
        return sum(w*max(0,s*excitation(dt))**1.38 for dt,w in
                   [(.0,.56),(.075,.28),(.20,.12),(.36,.04)])*(1-jump)
    pull={s:tendon(s) for s in (-1,1)}
    strain=[.097,.058,.123,.176,.154,.125,.164,.155][L]
    load=(pull[1]-pull[-1])
    spin=twist*[.098,0,.31,.175,.235,.24,.235,.22][L]
    if walking:spin=-.12*twist
    elif L==4:spin=.18*sin(p/2-.12)
    elif L==5:spin=.25*(feet[1][0].y-feet[-1][0].y)
    elif L==6:spin=.21*sin(p/2-.14)
    pitch=-[.033,.014,.044,.065,.058,.042,.063,.072][L]*cos(2*p-.48)
    if walking:pitch*=stride
    chest=[.12,0,-.35,-.27,.43,-.18,.28,-.32][L]*twist
    if L==4:
        # Keep the thumb-side shoulder forward through both accents.
        pointing=2*E((sin(p/2-.12)+.58)/1.16)-1
        chest=-pointing*(.19+.25*sin(p+.10)**2)
    if L==5:chest=.31*cos(p/2)
    if L==6:chest=-.32*sway
    if L==7:chest+=.37*sin(p/2)
    drive=stride if walking else 1
    lift=(.075 if L in (3,4,6,7) else .042)*drive
    if walking:lift*=.55
    # Solve costal margin to iliac crest distances in 3D. The neutral
    # lengths include yaw and pitch, so a twist cannot fake shortening.
    # A reaching limb and the opposite support leg brace the lower back.
    # Blend the prior side load into the spinal response during weight transfer.
    reach_load=max(0,min(1,(feet[-1][0]-feet[1][0]).length-.86))*drive
    brace=min(1,abs(chest-spin)*.7+reach_load+.4*stride)
    trail=strain*(excitation(.18)-excitation(.035))*(1-jump)
    def chain(curve):
        hip=Q((pitch,-curve*.61,spin))
        low=Q((pitch*(.65-.25*brace),-curve*(.48-.16*brace)-.22*trail,spin*(.60-.23*brace)))
        mid=Q((pitch*.20,curve*.16+.22*trail,spin*.16+chest*.32))
        thorax=Q((lift*sin(2*p-.95)-.31*pitch-.045*(1-beat)*drive,
                  curve*.39+.36*trail,.73*chest+.11*spin))
        origin=hip@Vector((0,0,.225))+low@Vector((0,0,.22))+mid@Vector((0,0,.275))
        lengths=[(origin+thorax@Vector((s*.515,0,.055))-hip@Vector((s*.59,0,.085))).length for s in (-1,1)]
        return lengths,hip,low,mid,thorax
    neutral=chain(0)[0]
    target=[length-strain*pull[s] for s,length in zip((-1,1),neutral)]
    curve=0
    for iteration in range(4):
        lengths=chain(curve)[0]
        grad=[(n-v)/.002 for n,v in zip(chain(curve+.002)[0],lengths)]
        # Only a shortening side can pull. Passive tissue resists bending.
        w=[.02+.04*brace+pull[s] for s in (-1,1)]
        delta=sum(c*g*(t-v) for c,g,t,v in zip(w,grad,target,lengths))
        curve+=(delta-.012*curve)/(.012+sum(c*g*g for c,g in zip(w,grad)))
    lengths,hip,low,mid,thorax=chain(curve)
    # Transfer weight through the supporting socket, not a fixed waist pivot.
    # Solve translation after the side constraints and before leg IK.
    support=.66*sway+.34*load
    span=[.118,.14,.177,.21,.37,.15,.29,.245][L]
    socket=Vector((.455*support,0,-.02))
    pivot=socket-hip@socket
    x=center+span*support+pivot.x
    travel+=.40*pivot.y
    avail=[]
    for s,(pt,rot) in feet.items():
        ankle=pt+rot@Vector((0,.01,.334))
        diff=ankle-Vector((x,travel,0))-hip@Vector((s*.455,0,-.02))
        avail.append(diff.z+m.sqrt(max(0,1.88**2-diff.x**2-diff.y**2)))
    top=min(avail)
    dip=[0,.043,.125,.156,.104,.081,.123,.14][L]
    h=top-(.001+.013*(1-beat)*stride if walking else .022+dip*(1-beat))
    if L==7:h-=.07*jump
    # Trace the actual pelvis, including contact-induced height changes.
    # Remove flight before compensating: the shoulders travel with the jump.
    if sample:return curve,h-.35*jump
    def history(dt):
        return build(L,max(0,b-dt) if walking else (b-dt)%8,True)
    shoulder_curve,prev_h=history(.13)
    _,older_h=history(.35)
    bounce=(h-.35*jump-prev_h)*.45+(h-.35*jump-older_h)*.55
    root.location=(x,travel,h)
    waist.location=root.location
    setpose(waist,hip)
    lumbar.location=waist.location+hip@Vector((0,0,.225))
    setpose(lumbar,low)
    thoracic.location=lumbar.location+low@Vector((0,0,.22))
    setpose(thoracic,mid)
    root.location=thoracic.location+mid@Vector((0,0,.275))-thorax@Vector((0,0,.72))
    setpose(root,thorax)
    gaze=Q((.045*cos(2*p-.63) if L>=2 else 0,-.10*shoulder_curve,chest*.34))
    setpose(neck,thorax.inverted()@gaze)
    for s,ear in [(-1,left),(1,right)]:
        delay=.32 if s<0 else .79
        amp=.04*stride if walking else (0 if L==1 else .105+.056*(L in [3,6,7]))
        setpose(ear,Q((amp*sin(2*p-delay),amp*s*sin(p-delay),-.07*twist if L!=1 else 0)))
    for s,(arm,elbow,hand,thigh,shin,shoe) in rig.items():
        # Shoulder opening, pitch and forearm elevation in torso coordinates.
        side=s*sway
        elbow_out=.34;reach=-.17;flick=.0;curl=0
        high=1.35+.72*side
        if walking:
            start=1-E((b-.5)/1.5);finish=E((b-8)/1.3)
            up=start if s<0 else finish
            elbow_out=.22+1.17*up
            reach=-.04+s*.52*twist
            high=.31+s*.47*twist+2.36*up
            flick=up*(.18+.29*sin(2*p))
        if L==1:
            high=1.27+.80*s*snap(p-.16)
        if L==2:
            elbow_out=.54+.31*(1+side)
            high=1.84-.65*side
            flick=.73*s*sin(p-.17)
        if L==3:
            # Shoulder pitch moves the arm. Adduction is measured
            # in the chest frame, independently of the scapula's roll.
            swing=-s*sin(p-.18)
            reach=-1.16-.40*swing
            fold=E((swing+.86)/1.86)
            curl=.12*cos(p-.42)*s*fold
        if L==4:
            # The shrug repeats each beat while the pointing side holds for two.
            active=E((s*sin(p/2-.12)+.58)/1.16)
            lead=2*active-1
            elbow_out=.32+.16*active
            reach=-.25-.24*active
        if L==5:
            elbow_out=.235
            high=1.08
            reach=-.08+.13*s*cos(p)
        if L==6:
            elbow_out=.26
            drive=-s*sin(p/2-.22)
            reach=-.14+.47*drive
        if L==7:
            elbow_out=1.06+.39*side+.64*jump
            high=1.57+1.12*side*(1-jump)+1.07*jump
            flick=.49*jump+.32*s*sin(p/2)
        upper=Q((reach,-s*elbow_out,0))
        lower=Q((0,-s*flick,0))@Q((-high,0,0))
        joint=upper.inverted()@lower
        # The high hip depresses its shoulder. Both blades soften the vertical bounce.
        lift=.055*(elbow_out-.34)
        forward=-.17*reach
        shrug=-s*(.14*curve+.28*shoulder_curve)-.64*bounce
        glide=0
        if L==2:glide=.14*s*cos(p+.37)
        if L==3:
            # Roll the raised scapula up and back through the crest of the swing.
            crest=max(0,-s*sin(p-.70))**2
            shrug+=.245*crest
            glide=.09*s*cos(p+.48)-.065*crest
        if L==4:
            accent=p+.14*max(0,-sin(p))**2
            shrug=active*(.12+.53*abs(sin(accent))**3)-.065*(1-active)-.52*bounce
            glide=.085*lead*sin(p+.10)**2
        if L==5:
            glide=.07*s*cos(p/2)
            shrug+=.18*sin(2*p-.65)+.06*s*cos(p)
        if L==6:glide=.08*s*cos(p/2+.35)
        if L==7:
            shrug+=.085*jump
            glide=.08*s*cos(p+.44)*(1-jump)
        base=Q((0,-s*lift,-s*forward))
        blade=Q((0,-s*(lift+shrug),-s*(forward+glide)))
        # Let the humerus counter-rotate so the hand still traces the intended stroke.
        follow=blade.inverted()@base
        upper=Q((0,0,0)).slerp(follow,.77)@upper
        if L==3:
            upper=blade.inverted()@Q((reach,0,0))@Q((0,s*.108,0))@Q((0,0,s*.13))
            joint=Q((-1.15*fold,0,0))
        if L==5:
            joint=Q((-.94-.12*s*cos(p-.20),0,0))
        if L==6:
            # Gather the opposite hand towards the ribs as the knee rises.
            # Let the other arm lengthen behind the hip. Two small heel accents.
            gather=.5-.5*drive
            joint=Q((-.24-1.31*gather-.16*gather*sin(2*p-.6),0,0))
        if walking and 1<b<9:
            walkmix=E(b-1)*E(9-b)
            upper=upper.slerp(Q((s*.48*cos(p),-s*.17,0)),walkmix)
            joint=joint.slerp(Q((-.29+.16*s*cos(p-.2),0,0)),walkmix)
        setpose(scaps[s],blade)
        setpose(arm,upper)
        setpose(elbow,joint)
        setpose(hand,Q((curl,-.14*s,.17*s*sin(p-.52) if L>1 else 0)))
        if L in (5,6):setpose(hand,Q((0,-.08*s,0)))
        footpos,rot=feet[s]
        ankle=footpos+rot@Vector((0,.01,.334))
        shoe.location=footpos;setpose(shoe,rot)
        pelvis=waist.location+hip@Vector((s*.455,0,-.02))
        axis=(ankle-pelvis).normalized()
        pole=Vector((s*.16,-1,0));pole=(pole-axis*axis.dot(pole)).normalized()
        distance=(ankle-pelvis).length
        along=(distance**2+.884**2-.996**2)/(2*distance)
        knee=pelvis+axis*along+pole*m.sqrt(max(0,.884**2-along**2))
        for o,begin,q in [(thigh,pelvis,knee),(shin,knee,ankle)]:
            o.location=begin;setpose(o,Vector((0,0,-1)).rotation_difference(q-begin))
    return capture()
for L in range(1,8):
    json.dump([build(L,i/12) for i in range(97)],open(out/('circle-base.json' if L==4 else f'level{L}.json'),'w'))
from mathutils import Quaternion
walk=[]
for i in range(265):
    beat=i/12
    base=build(0,min(beat,8)+max(0,i-216)/12)
    if 60<=i<=240:
        steps={k:v[:] for k,v in base.items() if k.startswith(('shoe','toe'))}
        forward=base['pelvis'][1]
        # Match cos(walk) to sin(monkey) before fading in the shoulder drive.
        dance=build(3,(beat+.5+.18/pi)%8)
        for k,v in dance.items():
            arm=k.startswith(('arm','fore','palm','scap'))
            amount=(E((beat-5)/3.2) if arm else E((beat-6.55)/1.32))*E((240-i)/24)
            raw=base[k]
            pos=Vector(v[:3])+Vector((0,forward if beat<8 else -2.6,0))
            base[k]=list(Vector(raw[:3]).lerp(pos,amount))+list(Quaternion(raw[3:]).slerp(Quaternion(v[3:]),amount))
        if 6.55<beat<8.18:
            # Keep the advancing shoe trajectory; transfer the dance pulse into
            # the knees on the last step, while the pelvis is still travelling.
            base.update(steps)
            def at(k):return Vector(base[k][:3])
            def rot(k):return Quaternion(base[k][3:])
            def put(k,x,q):base[k]=list(x)+list(q)
            gap=0
            for side,s in [('L',-1),('R',1)]:
                v=at('shoe'+side)-at('pelvis')-rot('pelvis')@Vector((.455*s,0,-.02))
                gap=min(gap,v.z+m.sqrt(1.8799**2-v.x*v.x-v.y*v.y))
            for k in base:
                if k not in steps:base[k][2]+=gap
            for side,s in [('L',-1),('R',1)]:
                hip=at('pelvis')+rot('pelvis')@Vector((.455*s,0,-.02))
                footpos=at('shoe'+side)
                u=(footpos-hip).normalized()
                pole=Vector((s*.16,-1,0))
                span=(footpos-hip).length
                x=(span**2+.884**2-.996**2)/(2*span)
                knee=hip+x*u+m.sqrt(.884**2-x*x)*(pole-u*u.dot(pole)).normalized()
                for k,start,end in [('thigh',hip,knee),('shin',knee,footpos)]:
                    put(k+side,start,Vector((0,0,-1)).rotation_difference(end-start))
    walk.append(base)
json.dump(dict(parents=P,frames=walk),open(out/'targets.json','w'))
