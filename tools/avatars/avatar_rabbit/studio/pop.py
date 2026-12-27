"""Two eight-count popping studies at 120 bpm. -Y is downstage, +Z is up."""
import json
from math import asin, pi, sin, cos, sqrt
from pathlib import Path

import bpy
from mathutils import Vector as V, Quaternion as Q

out = Path("avatar_rabbit-Final")
down = V((0, 0, -1))
x, y, z = (1,0,0), (0,1,0), (0,0,1)


def wave_drive(f, sign):
    t = 24-abs(f%48-24)
    def crest(offset,width=2.6):
        u = (t-12-sign*offset)/width
        return .5+.5*cos(pi*u) if abs(u)<1 else 0.
    # Let both shoulders share the load across the centre of the wave.
    # Leave the outer flank short enough to clear the elbow accent.
    inner = sign*(t-12)<1.9
    return crest(1.9,5.5 if inner else 3.1),crest(4.45),crest(6.4),crest(9)


def wave_angles(f, sign):
    # Bake only the travelling crest. The three links are collinear
    # between accents. avatar_rabbit.js adds the small per-passage recoil at playback.
    collar, elbow, wrist, fingers = wave_drive(f, sign)
    angles = [asin((.28*collar-.13)/.473),
              -.10+.68*elbow+.16*wrist-.28*collar,
              -.10+.50*wrist-.56*elbow-.045*collar,
              -.10+.68*fingers-.60*wrist-.14*elbow-.14*collar]
    # Let the arm yield in the frontal plane. The collar is not part of
    # the reach correction, and no joint has a vertical position target.
    lengths = (.473,.734,.707,.55)
    for _ in range(5):
        span = sum(l*cos(a) for l,a in zip(lengths,angles))
        grad = [0.]+[-l*sin(a) for l,a in zip(lengths[1:],angles[1:])]
        compliance = (0.,1/.734,1/.707,1/.55)
        step = (2.436-span)/(.32+sum(w*g*g for w,g in zip(compliance,grad)))
        angles = [a+step*w*g for a,w,g in zip(angles,compliance,grad)]
    return zip(("scap","arm","fore","palm"),lengths,angles)


def arm_wave(f, row):
    # Hold the trunk still. Elevate each scapula separately as the crest
    # crosses the collar. Rotate fixed-length links in the frontal plane.
    center = V(row["body"][:3])
    row["body"] = list(center)+[1,0,0,0]
    # Follow the passing crest with a slight turn, keeping the hips planted.
    # Only the gaze turn is commanded. Neck roll comes from muscle loads.
    look = Q(z,-.075*cos(pi*f/24))
    row["neck"] = list(center+V((0,0,1.05)))+list(look)
    for sign, side in ((-1,"L"), (1,"R")):
        pos = center + V((sign*.245,0,.57))
        for name,length,angle in wave_angles(f, sign):
            rotation = Q(y,-sign*angle)
            if name=="scap":
                row[name+side] = list(pos)+list(rotation)
                pos += rotation@V((sign*length,0,0))
                continue
            rotation = Q(y,-sign*pi/2) @ rotation
            row[name+side] = list(pos)+list(rotation)
            pos += rotation@V((0,0,-length))
    return row


def arm(row, side, a, target, pole):
    # Keep a continuous elbow plane and a little bend at full extension.
    d = target-a
    length = min(1.42, max(.51, d.length))
    u = d.normalized()
    w = a+length*u
    v = (pole-u*pole.dot(u)).normalized()
    reach = (length**2+.734**2-.707**2)/(2*length)
    elbow = a+u*reach+v*sqrt(.734**2-reach**2)
    for name, origin, direction in [('arm',a,elbow-a),('fore',elbow,w-elbow),('palm',w,w-elbow)]:
        row[name+side] = list(origin)+list(down.rotation_difference(direction))


def isolation(f, frames):
    """Keep one hand in world space as the chest travels around it."""
    # Stretch the planted A02 weight shifts over two four-count phrases.
    i,sub=divmod(f,2)
    row={}
    for name,a in frames[i].items():
        b=frames[i+1][name]
        if name.startswith("toe"):
            row[name]=a
        else:
            row[name]=list(V(a[:3]).lerp(V(b[:3]),sub*.5))+list(
                Q(a[3:]).slerp(Q(b[3:]),sub*.5))
    phase=2*pi*f/96
    sway=sin(2*phase)
    twist=.40*sin(phase)+.15*sin(2*phase-.3)
    lean=.24*sin(2*phase-.55)+.093*sin(phase)
    pitch=.19*(1-cos(phase))*.5+.055*sin(4*phase)
    # Propagate from the pelvis rather than translating the shoulder alone.
    center=V(row["pelvis"][:3])
    rotation=Q(row["pelvis"][3:])
    for name,length,t in (("lumbar",.225,.32),("thoracic",.22,.68),("body",.275,1.)):
        center+=rotation@V((0,0,length))
        rotation=Q(z,t*twist)@Q(x,t*pitch)@Q(y,t*lean)
        row[name]=list(center)+list(rotation)
    row["neck"]=list(center+rotation@V((0,0,1.06)))+list(
        Q(z,.28*twist-.18)@Q(y,-.28*lean)@Q(x,.2*pitch))
    for sign,side in ((-1,"L"),(1,"R")):
        pivot=center+rotation@V((sign*.245,0,.57))
        if side=="L":
            target=V((-1.36,-.72,3.68))
            reach=(target-pivot).length
            blade=rotation@Q(z,.26+.55*(reach-1.45))@Q(y,.10+.14*sway)
            pole=V((-.35,.16,-1))
        else:
            target=center+rotation@V((.91,-.71,.05+.10*cos(2*phase-.6)))
            blade=rotation@Q(y,.10*sway)
            pole=V((.85,.18,-1))
        row["scap"+side]=list(pivot)+list(blade)
        arm(row,side,pivot+blade@V((sign*.473,0,0)),target,pole)
    # Maintain the hand's orientation independently of forearm rotation.
    row["palmL"][3:]=list(Q(y,-.24)@Q(x,pi-.32))
    return row


if __name__ == "__main__":
    for kind in (14,15):
        frames = json.loads((out/'level2.json').read_text())
        if kind==14:
            clip = [arm_wave(i,frames[0].copy()) for i in range(96)]
        else:
            clip = [isolation(i,frames) for i in range(96)]
        (out/f'level{kind}.json').write_text(json.dumps(clip+[clip[0]]))
