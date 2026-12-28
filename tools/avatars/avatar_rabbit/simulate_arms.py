"""Re-simulate the avatar_rabbit-Final monkey take with finite shoulder/elbow torques."""
import json
from pathlib import Path
import sys
import numpy as np
import mujoco as mj
from extract import keys


def smooth(x):
    t = min(1.,max(0.,x))
    return t*t*(3.-2.*t)


def relaxed_error(model,d,side,e):
    # Infer extension from the measured links, not the animation clock.
    arm,fore = (d.body(name+side).xmat.reshape(3,3) for name in ('arm','fore'))
    extension = arm[:,2]@fore[:,2]
    straight = smooth((extension-.29)/.68)
    raised = smooth((-fore[2,2]-.32)/.60)*smooth((.08-extension)/.38)
    sign = 1 if side=='L' else -1
    j = model.joint('fore'+side).dofadr[0]
    # Local +Z runs back from wrist to elbow. Roll toward the back/down
    # on extension; ease toward the cheek at the top of the stroke.
    e[j+2] += sign*np.deg2rad(52*straight-22*raised*(1-straight))
    j = model.joint('palm'+side).dofadr[0]
    # Flexion follows the rotating palm plane. No added wrist axial twist.
    e[j] += np.deg2rad(5+10*raised)
    e[j+1] += sign*np.deg2rad(6*straight-3*raised)


def simulate(folder, out, sample=None, relaxed=True):
    data = json.loads((folder/'targets.json').read_text())
    frames = json.loads((folder/'level3.json').read_text())
    model = mj.MjModel.from_xml_path(str(folder/'avatar_rabbit.xml'))
    model.opt.timestep=1/1920
    dt = model.opt.timestep
    steps = round(1/(24*dt))
    # Mass (kg), length and radius (m), centre fraction, stiffness (Nm/rad),
    # damping (Nms/rad), torque limit (Nm). Stylized figure, not human data.
    links = [('arm', .105, .1835, .034, .44, 8., .48, 2.4),
             ('fore', .075, .17675, .028, .44, 3.6, .15, 1.1),
             ('palm', .045, .079, .033, .45, 1.5, .05, .35)]
    controls = []
    for side in 'LR':
        for name,mass,length,radius,center,kp,kd,limit in links:
            b = model.body(name+side)
            b.mass[0] = mass
            b.ipos[:] = (0,0,-center*length)
            transverse = mass*(length**2/12+radius**2/4)
            b.inertia[:] = (transverse,transverse,mass*radius**2/2)
            j = model.joint(name+side).dofadr[0]
            controls.append((slice(j,j+3),kp,kd,limit))
    d = mj.MjData(model)
    mj.mj_setConst(model,d)
    mj.mj_resetData(model,d)
    path = np.tile(model.qpos0,(len(frames),1))
    for q,frame in zip(path,frames):
        q[:3] = np.array(frame['pelvis'][:3])*.25
        q[3:7] = frame['pelvis'][3:7]
        for k,parent in data['parents'].items():
            if not parent or k.startswith(('shaft','toe')):continue
            j = model.joint(k).qposadr[0]
            inverse = np.array(frame[parent][3:7])*[1,-1,-1,-1]
            mj.mju_mulQuat(q[j:j+4],inverse,np.array(frame[k][3:7]))
            # Flex in the existing elbow plane before solving the PD torques.
            if k in ('foreL','foreR'):
                height = frame['palm'+k[-1]][2]-frame['arm'+k[-1]][2]
                t = np.clip((height-.02)/.58,0,1)
                down = np.array([0.,0.,-1.])
                direction = np.empty(3)
                mj.mju_rotVecQuat(direction,down,q[j:j+4])
                axis = np.cross(down,direction)
                length = np.linalg.norm(axis)
                if t and length > 1e-6:
                    extra = np.empty(4)
                    mj.mju_axisAngle2Quat(extra,axis/length,np.deg2rad(42)*t*t*(3-2*t))
                    mj.mju_mulQuat(q[j:j+4],extra,q[j:j+4].copy())
                # Roll about local Z without changing the elbow plane.
                # The palm normal (+Y) aims toward the sagittal plane.
                world = np.empty(4)
                mj.mju_mulQuat(world,np.array(frame[parent][3:7]),q[j:j+4])
                inward = np.empty(3)
                mj.mju_rotVecQuat(inward,np.array([1. if k=='foreL' else -1.,0.,0.]),
                                  np.array(frame['body'][3:7]))
                local = np.empty(3)
                mj.mju_rotVecQuat(local,inward,world*[1,-1,-1,-1])
                roll = np.empty(4)
                mj.mju_axisAngle2Quat(roll,np.array([0.,0.,1.]),np.arctan2(-local[0],local[1]))
                mj.mju_mulQuat(q[j:j+4],q[j:j+4].copy(),roll)
            elif k in ('palmL','palmR'):
                # Neutral wrist. Let the torque controller absorb residual lag.
                q[j:j+4] = [1,0,0,0]
    n = len(path)-1
    vel = np.zeros((n,model.nv))
    for i in range(n):
        mj.mj_differentiatePos(model,vel[i],1/24,path[i],path[i+1])
    d.qpos[:] = path[0]
    w = np.full(model.nv,75.)
    w[:6] = 60
    for side in 'LR':
        j = model.joint('ear'+side).dofadr[0]
        w[j:j+3] = 17
        w[model.joint('toe'+side).dofadr[0]] = 0
    e = np.zeros(model.nv)
    result = []
    peaks = np.zeros(6)
    for step in range(-steps*n,steps*n):
        i = step//steps%n
        target = path[i].copy()
        mj.mj_integratePos(model,target,vel[i],(step%steps)*dt)
        mj.mj_step1(model,d)
        mj.mj_differentiatePos(model,e,1,d.qpos,target)
        accel = w*w*e+1.76*w*(vel[i]-d.qvel)
        for j,*_ in controls:accel[j] = 0
        mj.mj_mulM(model,d,d.qfrc_applied,accel)
        if relaxed:
            for side in 'LR':
                relaxed_error(model,d,side,e)
        for idx,(j,kp,kd,limit) in enumerate(controls):
            torque = kp*e[j]+kd*(.35*vel[i,j]-d.qvel[j])
            if relaxed and idx%3==1:
                torque[2] = 1.6*e[j][2]+.069*(.35*vel[i,j][2]-d.qvel[j][2])
            elif relaxed and idx%3==2:
                torque = .65*e[j]-.048*d.qvel[j]
            mag = np.linalg.norm(torque)
            d.qfrc_applied[j] = torque*(limit/max(limit,mag))
            if step>=0:peaks[idx] = max(peaks[idx],min(mag,limit))
        load = 4.5*np.clip(target[0]/.029,-1,1)
        for side,force in [('L',load),('R',-load)]:
            b = d.body('shoe'+side)
            mj.mj_applyFT(model,d,np.array([0.,0.,force]),np.zeros(3),b.xpos,b.id,d.qfrc_applied)
        if step>=0 and step%steps==0:
            if sample is not None:
                sample(model,d)
            result.append({k:(list(d.body(k).xpos*4)+list(d.body(k).xquat))[:7 if k in keys[:6] else 3] for k in keys})
        mj.mj_step2(model,d)
    assert not any(w.number for w in d.warning) and len(result)==96
    print('peak torque Nm',peaks,'gravity',model.opt.gravity)
    out.write_text('[\n'+',\n'.join(json.dumps({k:[round(x,5) for x in a] for k,a in r.items()},separators=(',',':')) for r in result)+'\n]\n',newline='\n')


if __name__=='__main__':simulate(Path(sys.argv[1]),Path(sys.argv[2]),relaxed='--held' not in sys.argv)
