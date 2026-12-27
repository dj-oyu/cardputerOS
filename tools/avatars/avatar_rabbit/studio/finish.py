# Screen L is the teacher's right hand. Hold her left shoulder at its crest.
import json,os,math,bpy
from mathutils import Vector as V, Quaternion as Q
os.chdir("avatar_rabbit-Final")
monkey=json.load(open('level3.json'))
hips=json.load(open('akimbo.json'))
peak=max(range(72,96),key=lambda i:hips[i]['armR'][2])
def ease(t):
    t=max(0,min(1,t))
    return t*t*(3-2*t)
def down(v):return V((0,0,-1)).rotation_difference(v)
def put(k,pos,rot):p[k]=list(pos)+list(rot)
def pos(k):return V(p[k][:3])
def rot(k):return Q(p[k][3:])
def accessories(i):
    slide=-.086*ease((i-41)/49)+.106*ease((i-119)/7)-.020*ease((i-126)/6)
    extension=ease((i-103)/13)
    return [0,slide*.28,slide],[.107*extension,0,-.09-.19*extension],Q((0,1,0),-.64*extension)
out=[]
previous=Q(hips[peak]['foreL'][3:])
for i in range(96,145):
    f=peak
    p=dict(hips[f])
    u=ease((i-98)/21)
    head=Q((0,1,0),-.19+.375*u)@Q((1,0,0),-.105*u)
    delta=head@rot('neck').inverted()
    for k in ('earL','earR'):
        put(k,pos('neck')+delta@(pos(k)-pos('neck')),delta@rot(k))
    put('neck',pos('neck'),head)
    shift,tip,point=accessories(i)
    if i>98:
        head=rot('neck')
        u=ease((i-98)/21)
        start=pos('palmL')
        goal=pos('neck')+head@(V((-.811,-.777,.057))+V(shift))
        wrist=start.lerp(goal,u)+head@V((-.065,-.31,-.09))*math.sin(math.pi*u)
        shoulder=pos('armL')
        d=wrist-shoulder
        axis=d.normalized()
        # Move the elbow from outside the waist to below the hand.
        pole=(pos('foreL')-shoulder).normalized().lerp(V((-.31,-.47,-1)),ease(u*1.35))
        pole=(pole-axis*axis.dot(pole)).normalized()
        dist=d.length
        x=(dist*dist+.734**2-.707**2)/(2*dist)
        elbow=shoulder+axis*x+pole*math.sqrt(.734**2-x*x)
        put('armL',shoulder,down(elbow-shoulder))
        # Transport the sleeve frame through the vertical without an axial flip.
        previous=(previous@V((0,0,-1))).rotation_difference(wrist-elbow)@previous
        put('foreL',elbow,previous)
        put('palmL',wrist,rot('palmL').slerp(head@Q((1,0,0),math.pi),u))
    p['accessories']=[shift,tip,list(point)]
    out.append(p)
json.dump(out,open('finish.json','w'))
print("freeze",peak)
