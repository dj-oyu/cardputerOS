"""A13. Single Fresno. Authored at 24 Hz / 60 bpm, facing -Y."""
import json
from math import pi, sin, cos, sqrt
import sys
from pop import Q, V, arm, down, out, x, y, z


def ease(t):
    u = min(1, max(0, t))
    return u*u*(3-2*u)


def pulse(t, width):
    return max(0, 1-(t/width)**2)**2


def step(f):
    row = {}
    def put(key, origin, rotation):
        row[key] = list(origin) + list(rotation)

    # Arrive on the screen-left (dancer's right) foot at count one.
    # The heel starts turning before the pelvis, and the rib cage follows.
    # Four counts. Settle after the recoil, then hold until the upbeat.
    beat, phase = divmod(f, 24)
    # Arrive before the beat. Leave three frames of quiet silhouette
    # before the contraction, then release into a second, unaccented bounce.
    t = beat + min(1., max(0., (phase-10)/10))
    travel = beat + ease((phase-9)/13)
    dt = (phase+12)%24-12
    accent = (1., .78, .90, 1.10)[((f+12)//24)%4]
    def strike(delay=0):
        if "--no-hit" in sys.argv:
            return 0
        u = dt-delay
        return accent*(-.34*pulse(u+1.65,1.7) + pulse(u-.35,1.55)
                       -.29*pulse(u-2.35,1.55) + .09*pulse(u-4,1.2))

    def side(delay):
        return -sin(1.28*cos(pi*(travel-delay)))/sin(1.28)
    weight = side(-.02)
    # Two knee pulses in a count. The heel turn lives on the second.
    groove = cos(2*pi*travel)
    sink = .14*pulse(dt+2.5,4.5)+.19*pulse(phase-14,4.8)
    size = .96+.04*cos(.5*pi*t)
    hip = Q(z,-.21*side(-.09)) @ Q(y,-.088*weight)
    root = V((.284*weight, .045, 0))
    legs = []
    for s, suffix in ((-1,'L'),(1,'R')):
        # Pivot at the ball of the foot. The free heel leads on the pickup.
        free = (1-s*weight)*.5
        yaw = -.36*side(-.04-.14*free)
        pitch = .155*(1-groove)*.5 + .052*free
        sole = Q(z,yaw) @ Q(x,pitch)
        pin = V((s*.52,-.404,0))
        ankle = pin - sole @ V((-s*.056,-.412,-.334))
        socket = hip @ V((s*.455,0,-.02))
        v = ankle-root-socket
        legs.append((s,suffix,ankle,sole,socket,v.z+sqrt(1.88**2-v.x*v.x-v.y*v.y)))
    root.z = min(leg[-1] for leg in legs)-.075-sink+.037*strike(-.65)
    put('pelvis',root,hip)
    for s,suffix,ankle,sole,socket,_ in legs:
        a = root+socket
        direction = ankle-a
        length = direction.length
        u = direction.normalized()
        pole = sole @ V((.10*s,-1,0))
        v = (pole-u*pole.dot(u)).normalized()
        span = (.884**2-.996**2+length**2)/(2*length)
        knee = a+u*span+v*sqrt(.884**2-span**2)
        thigh = down.rotation_difference(knee-a)
        put('thigh'+suffix,a,thigh)
        put('shaft'+suffix,a+thigh@V((s*.092,.018,-.111)),thigh)
        put('shin'+suffix,knee,down.rotation_difference(ankle-knee))
        put('shoe'+suffix,ankle,sole)
        put('toe'+suffix,ankle+sole@V((0,-.128,-.148)),sole)

    pos = root
    turn = side(.058)
    for key, height, rotation in [
        ('lumbar',.225,Q(z,-.09*weight)@Q(y,.075*turn+.10*weight*strike(-.55))@Q(x,.055+.32*sink-.08*strike(-.45))),
        ('thoracic',.22,Q(z,-.13*turn)@Q(y,.16*turn+.105*weight*strike(-.25))@Q(x,.085+.48*sink-.16*strike(-.25))),
        ('body',.275,Q(z,-.32*turn)@Q(y,.11*turn-.12*weight*strike())@Q(x,.13+.52*sink-.21*strike())),
    ]:
        pos += hip @ V((0,0,height))
        put(key,pos,rotation)
        hip = rotation
    chest = rotation
    neck = pos + chest @ V((0,0,1.05))
    # The neck rides on the rib cage. Only a small residual pitch lags.
    head = Q(z,.09*turn)@Q(y,-.094*side(.13))@Q(x,.05-.055*strike(.85))
    put('neck',neck,head)
    for s,suffix in ((-1,'L'),(1,'R')):
        ear = Q(y,s*.09*cos(2*pi*(t-.1)))@Q(x,.07*sin(2*pi*(t-.16)))
        put('ear'+suffix,neck+head@V((s*.36,-.08,.9)),head@ear)
        # An arc from the hip toward the lens. Drop the opposite hand.
        # Keep the elbow readable in the frontal silhouette.
        lift = ease(.50-.54*s*cos(pi*(t-.035)))
        kick = (.56+.44*lift)*strike(.35)
        pivot = pos+chest@V((s*.26,0,.56))
        blade = chest@Q(z,-s*(.36*lift-.10-.23*kick))@Q(y,-s*(.19*lift+.29*kick))
        put('scap'+suffix,pivot,blade)
        shoulder = pivot+blade@V((s*.47,0,0))
        # Fold while the knee loads, extend just after the shoulder, then
        # catch the rebound. Keep the reaching direction steady in azimuth.
        load = pulse(dt+1.65, 2.55)
        snap = pulse(dt-1, 1.65)
        catch = pulse(dt-3.1, 1.85)
        drive = lift**3 * accent if "--no-hit" not in sys.argv else 0.
        fold = drive*(load+.46*catch)
        angle = .15+1.42*lift-.045*fold
        reach = 1.35+.055*lift-.24*sin(pi*lift)
        # Cosine law for the same upper/lower links as pop.arm.
        bend = (154.3-25*fold+6*drive*snap)*pi/180
        span = sqrt(.734**2+.707**2-2*.734*.707*cos(bend))
        reach += lift**3*(span-1.405)
        az = .22+.39*lift*size-.24*sin(pi*lift)
        distal = V((s*sin(az)*sin(angle),-cos(az)*sin(angle),-cos(angle)))
        target = shoulder+reach*distal
        pole = V((s*(.66+.12*lift-.73*fold),.32-.3*fold,-1))
        arm(row,suffix,shoulder,target,pole)
    return row


clip = [step(i) for i in range(96)]
(out/'level13.json').write_text(json.dumps(clip+[clip[0]]))
