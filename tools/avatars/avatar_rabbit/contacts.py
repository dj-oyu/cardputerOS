"""Bake shared articulated hand poses for the waist and glasses."""
import sys,json
from pathlib import Path
from math import cos,sin
import numpy as np
from a12 import ease
from hip_contact import solve
from hand_study import fingers,project
from round_study import soften,sample


def pinch(opening):
    # Bend the index in the opposition plane. Solve the two distal thumb
    # links against its pad, keeping a fingertip radius on either side.
    hand=fingers(0.)
    across=np.array([.4,np.sqrt(.84),0.])
    up=np.array([0.,0.,1.])
    index=hand[0]
    for i,(length,angle) in enumerate(zip((23,14,11),(3,50,120)),2):
        t=np.deg2rad(angle)
        index[i]=index[i-1]+length*(cos(t)*up+sin(t)*across)
    thumb=hand[4]
    # Oppose the pads across the temple, leaving room for the painted bar.
    gap=23+10*opening
    thumb[1]=thumb[0]+25*(np.sqrt(.99)*across+.1*up)
    thumb[3]=index[-1]+gap*(.22*across-np.sqrt(1-.22**2)*up)
    delta=thumb[3]-thumb[1]
    dist=np.linalg.norm(delta)
    along=(dist**2+24**2-16**2)/(2*dist)
    axis=delta/dist
    out=across-axis*(axis@across)
    thumb[2]=thumb[1]+along*axis+np.sqrt(24**2-along**2)*out/np.linalg.norm(out)
    # Fold the other rays back off the index silhouette.
    hand[1:4]=fingers(curl=[0,.88,.96,1.01])[1:4]
    for chain in hand[1:4]:
        chain[2:]=chain[1]+(chain[2:]-chain[1])@camera_yaw(-.31).T
    return hand


# Same yaw as the torso in dual.projection. Model proportions are set
# once in frontal space, never from camera angle or handedness.
WAIST_DEPTH=.5
PINCH_Z_DEG=-40
PINCH_Y_DEG=-20


def pinch_rotation(blend,x_deg,y_deg):
    # Local axes: radial, palmar, distal. Apply the selected twist first,
    # then test flexion and deviation in that rotated hand frame.
    x,y,z=np.deg2rad([x_deg,y_deg,PINCH_Z_DEG])*blend
    twist=np.array([[cos(z),-sin(z),0],[sin(z),cos(z),0],[0,0,1]])
    bend=np.array([[1,0,0],[0,cos(x),-sin(x)],[0,sin(x),cos(x)]])
    return twist@bend@camera_yaw(y)


def camera_yaw(angle):
    c,s=cos(angle),sin(angle)
    return np.array([[c,0,s],[0,1,0],[-s,0,c]])


def pose(side,view,reach,rest,translation=(0,0,0),opening=0.,wrist=None):
    press=pinch(opening)
    chains=[]
    for start,end in zip(rest,press):
        # Blend link directions while preserving individual bone lengths.
        points=[start[0]]
        for a,b in zip(np.diff(start,axis=0),np.diff(end,axis=0)):
            d=a*(1-reach)+b*reach
            points.append(points[-1]+d*np.linalg.norm(a)/np.linalg.norm(d))
        chains.append(np.array(points))
    yaw=.40
    angle=yaw+(-1.49-yaw)*reach
    depth=-.48*(1-reach)-.02*reach
    d=np.array([cos(angle)*cos(depth),sin(angle)*cos(depth),-sin(depth)])
    radial=np.array([sin(angle),-cos(angle),0])
    palm=np.cross(d,radial)
    roll=-.91*(1-reach)-2.56*reach
    rot=np.column_stack((radial*cos(roll)-palm*sin(roll),
                         palm*cos(roll)+radial*sin(roll),d))
    if wrist is not None:
        rot=rot@pinch_rotation(*wrist)
    if side:rot[0]*=-1
    # Bake the relief of the illustrated hand before the camera transform.
    # Release it during the lift so the OK pose keeps its original proportions.
    model=np.diag([1.,1.,WAIST_DEPTH+(1-WAIST_DEPTH)*reach])@rot
    camera=camera_yaw(1.04*view*(1-reach))
    rot=camera@model
    holes=[]
    outer,thumb,digits=project(chains,rot,split=True,articulated=True,holes=holes)
    # Skip slivers of the hidden thumb that would ink as isolated dots.
    thumb=[p for p in thumb if np.linalg.norm(np.ptp(p,axis=0))>=10]
    outline=soften(sample(outer),3+reach,0)
    # Preserve the negative space between the opposed pads. Ignore gaps
    # between the three raised fingers during the reach.
    hole=[]
    if reach>.8:
        center=(rot@np.mean([chains[0][2],chains[4][2]],axis=0))[:2]
        for loop in holes:
            if np.linalg.norm(np.mean(loop,axis=0)-center)<12:
                hole=soften(sample(loop),24,0)[::3].round(2).tolist()
                break
    tip=rot@((chains[0][-1]+chains[4][-1])*.5)
    # Seat the carpus at the outer lip, leaving the digits over the belt.
    anchor=np.array([14 if side else -14,-12,0])
    offset=(camera@(model@translation+anchor))[:2]*(1-reach)
    return dict(hole=hole,offset=offset.tolist(),paths=[outline.round(2).tolist(),*thumb,*digits],tip=tip[:2].tolist())


def bake(root,count,x_deg=0.,y_deg=PINCH_Y_DEG):
    rest,forces,shift,vel=solve(count)
    if not np.array_equal(forces>.01,np.arange(4)<count):
        raise ValueError(f'Unexpected crest contacts: {forces}')
    print('hook',count,'mean contact N',forces.round(3))

    # Convert the crest-relative hand translation back to the rig.
    # Count 2 is the reference location for the illustrated hip.
    translation=np.array([14*(count-2),shift[0],shift[1]])
    waist=[[pose(j,v,0.,rest,translation) for j in range(2)] for v in range(2)]
    orbit=[]
    for i in range(48):
        t=min(1,max(0,(i-4)/26))
        v=t*t*t*(10-15*t+6*t*t)
        orbit.append([pose(0,v,ease((i-6)/12),rest,translation,1-ease((i-18)/5),
                           (ease((i-10)/10),x_deg,y_deg)),pose(1,v,0,rest,translation)])
    (root/'contacts.json').write_text(json.dumps(dict(waist=waist,orbit=orbit,count=count,force=forces.tolist(),shift=shift.tolist()),separators=(',',':')))


if __name__=='__main__':
    import argparse
    parser=argparse.ArgumentParser()
    parser.add_argument('root',type=Path)
    parser.add_argument('--hooks',type=int,choices=range(5),default=2)
    parser.add_argument('--pinch-x',type=float,default=0.)
    parser.add_argument('--pinch-y',type=float,default=PINCH_Y_DEG)
    args=parser.parse_args()
    bake(args.root,args.hooks,args.pinch_x,args.pinch_y)
