"""B3 movement laboratory. Python 3.11 with mujoco 4.2 and numpy."""
import json,sys,os,math
from pathlib import Path
import numpy as np
import mujoco as mj
import xml.etree.ElementTree as X
os.chdir(Path(__file__).resolve().parent)
data=json.load(open('targets.json'))
parents=data['parents']
def vec(v):return ' '.join(f'{x:.9g}' for x in v)
def relative(pose,k):
    par=parents[k]
    x=np.array(pose[k])
    if not par:return np.r_[x[:3]*.25,x[3:]]
    y=np.array(pose[par])
    qi=y[3:]*[1,-1,-1,-1]
    a=np.zeros(7)
    mj.mju_rotVecQuat(a[:3],(x[:3]-y[:3])*.25,qi)
    mj.mju_mulQuat(a[3:],qi,x[3:])
    return a
def depth(k):return 0 if not parents[k] else 1+depth(parents[k])
def build():
    root=X.Element('mujoco',model='B3')
    def add(el,tag,**attrs):return X.SubElement(el,tag,attrs)
    add(root,'compiler',angle='radian',meshdir='meshes')
    add(root,'option',timestep=str(1/480),integrator='implicitfast',iterations='32')
    vis=add(root,'visual')
    add(vis,'global',offwidth='640',offheight='720')
    add(vis,'quality',offsamples='2',shadowsize='1024')
    add(vis,'headlight',ambient='.47 .47 .53',diffuse='.35 .35 .35',specular='.05 .05 .05')
    asset=add(root,'asset')
    add(asset,'texture',type='skybox',builtin='gradient',rgb1='.19 .35 .61',rgb2='.65 .82 .96',width='512',height='3072')
    world=add(root,'worldbody')
    add(world,'light',pos='-1 -2 3',dir='.3 .4 -1',diffuse='.55 .54 .5',specular='.1 .1 .1')
    add(world,'geom',name='floor',type='plane',size='4 4 .01',rgba='.72 .85 .93 1',friction='1.4 .01 .001')
    add(world,'camera',name='front',pos='0 -4.4 1.19',xyaxes='1 0 0 0 .09 1',fovy='27')
    add(world,'camera',name='walk',pos='-3.14 -3.36 1.17',xyaxes='.707 -.707 0 .07 .07 1',fovy='28')
    palette=['.034 .126 .76 1','.96 .976 1 1','1 .22 .24 1','1 1 1 1','.46 .76 .98 1','.045 .11 .41 1','.84 .89 .99 1']
    parts={}
    for k in sorted(parents,key=lambda k:depth(k)):
        par=parents[k]
        pos=relative(data['frames'][0],k)[:3]
        ob=add(parts[par] if par else world,'body',name=k,pos=vec(pos))
        parts[k]=ob
        if k.startswith('shaft'):continue
        if k.startswith('toe'):
            add(ob,'joint',name=k,type='hinge',axis='1 0 0',limited='true',range='-.40 .12',
                stiffness='2.6',springref='.052',damping='.115',armature='.00045')
        elif par:add(ob,'joint',name=k,type='ball',armature='.001')
        else:add(ob,'freejoint',name=k)
        mass=1.05 if k in ('body','pelvis') else 1.2 if k=='neck' else .25 if k.startswith(('thigh','shin','shoe')) else .08
        inertia=mass*(.024 if k in ['neck','body','pelvis'] else .003)
        com='0 0 0'
        if k.startswith('thigh'):
            neck=relative(data['frames'][0],'shaft'+k[-1])[:3]*.25
            com=vec(neck*.58+np.array([0,0,-.221])*.42)
        add(ob,'inertial',pos=com,mass=str(mass),diaginertia=vec([inertia]*3))
        for path in sorted(Path('meshes').glob(k+'_*.obj')):
            if k=='lumbar' or k.startswith('shoe'):continue
            add(asset,'mesh',name=path.stem,file=path.name)
            add(ob,'geom',type='mesh',mesh=path.stem,rgba=palette[int(path.stem[-1])],contype='0',conaffinity='0',group='1')
    add(asset,'mesh',name='specs',file='specs_0.obj')
    add(parts['neck'],'geom',name='specs',type='mesh',mesh='specs',rgba=palette[0],contype='0',conaffinity='0',group='1')
    add(parts['palmL'],'geom',name='index',type='ellipsoid',size='.018 .018 .036',pos='0 0 -.0225',rgba=palette[1],contype='0',conaffinity='0',group='1')
    shirt=json.load(open('shirt.json'))
    deform=add(root,'deformable')
    skin=add(deform,'skin',name='shirt',rgba=palette[0],
             vertex=vec(shirt['vertex']),face=vec(shirt['face']))
    for name,(pos,quat,ids,w) in shirt['bones'].items():
        add(skin,'bone',body=name,bindpos=vec(pos),bindquat=vec(quat),
            vertid=vec(ids),vertweight=vec(w))
    tendon=add(root,'tendon')
    for side in 'LR':
        rear,front='shoe'+side,'toe'+side
        # A passive tie from heel to first metatarsal stretches as the arch flattens.
        inner=.014 if side=='L' else -.014
        for key,name,x,y,z,width in [(rear,'heel',0,.046,-.0635,.030),
                                      (front,'hallux',inner,-.071,-.0265,.035)]:
            point=vec([x,y,z])
            add(parts[key],'geom',name=name+side,type='capsule',size='.020',
                fromto=vec([x-width,y,z,x+width,y,z]),rgba='0 0 0 0',
                friction='1.4 .01 .001',solref='.006 1',group='3',contype='2',conaffinity='1')
            add(parts[key],'site',name=name+side,pos=vec([x,y,z-.015]),size='.001',rgba='0 0 0 0')
        tie=add(tendon,'spatial',name='plantar'+side,stiffness='3500',damping='14',
                springlength='0 .146',rgba='0 0 0 0')
        for name in ('heel','hallux'):add(tie,'site',site=name+side)
        for path in sorted(Path('meshes').glob(rear+'_*.obj')):
            pts=[];faces=[]
            for line in path.read_text().splitlines():
                tag,*row=line.split()
                if tag=='v':pts.append(list(map(float,row)))
                if tag=='f':faces.extend(int(n)-1 for n in row)
            pts=np.array(pts)
            skin=add(deform,'skin',name=path.stem,rgba=palette[int(path.stem[-1])],
                     vertex=vec(pts.ravel()),face=vec(faces))
            u=np.clip((-pts[:,1]-.002)/.062,0,1)
            u=u*u*(3-2*u)
            for key,pos,w in [(rear,'0 0 0',1-u),(front,'0 -.032 -.037',u)]:
                ids=np.flatnonzero(w>0)
                add(skin,'bone',body=key,bindpos=pos,bindquat='1 0 0 0',vertid=vec(ids),vertweight=vec(w[ids]))
    X.indent(root)
    X.ElementTree(root).write('b3.xml')
if '--build' in sys.argv:build()
model=mj.MjModel.from_xml_path('b3.xml')
dt=model.opt.timestep
def angles(frame):
    arr=model.qpos0.copy()
    for k,par in parents.items():
        if k.startswith('shaft'):continue
        if k.startswith('toe'):continue
        a=model.joint(k).qposadr[0]
        q=relative(frame,k)
        if par:arr[a:a+4]=q[3:]
        else:arr[:7]=q
    return arr
def simulate(label,frames,renderer):
    d=mj.MjData(model)
    path=np.array([angles(v) for v in frames])
    vel=np.zeros((len(path),model.nv))
    for j in range(len(path)-1):mj.mj_differentiatePos(model,vel[j],1/24,path[j],path[j+1])
    d.qpos[:]=path[0]
    w=np.full(model.nv,75.)
    w[:6]=60.
    for k in ['earL','earR']:
        i=model.joint(k).dofadr[0];w[i:i+3]=17
    if label=='level1':w[6:]=88
    e=np.zeros(model.nv)
    traj=[];stats=[];states=[]
    pad_ids=[model.geom(k+s).id for s in 'LR' for k in ('heel','hallux')]
    arch_dof=[model.joint('toe'+s).dofadr[0] for s in 'LR']
    arch_q=[model.joint('toe'+s).qposadr[0] for s in 'LR']
    detail=[]
    w[arch_dof]=0
    contact_frames=[0,0];forces=[]
    # Warm-up an entire cycle. Pose case starts held.
    n=len(path)-1
    for step in range(-n*20 if label not in ('walk','strut','finish') else -100,n*20):
        f=step//20%n if step>=0 or label not in ('walk','strut','finish') else 0
        sub=step%20
        idle=step<0 and label in ('walk','strut','finish')
        target=path[f].copy()
        v=vel[f] if not idle else vel[-1]
        mj.mj_integratePos(model,target,v,sub*dt)
        mj.mj_step1(model,d)
        mj.mj_differentiatePos(model,e,1,d.qpos,target)
        # Mass-weighted PD, including a virtual six-axis support at the pelvis.
        mj.mj_mulM(model,d,d.qfrc_applied,w*w*e+1.76*w*(v-d.qvel))
        d.qfrc_applied[arch_dof]=0
        if label in ('level1','level2','level3','twistHip','akimbo','bow'):
            # Shift the commanded normal load between planted ankles.
            transfer=4.5*np.clip(target[0]/.029,-1,1)
            for side,delta in [('L',transfer),('R',-transfer)]:
                body=d.body('shoe'+side)
                mj.mj_applyFT(model,d,np.array([0.,0.,delta]),np.zeros(3),body.xpos,body.id,d.qfrc_applied)
        if step>=0:
            contacts=[c.dist for c in d.contact]
            stats.append([len(contacts),min(contacts+[0]),np.max(np.abs(d.qvel[3:])),*d.qfrc_applied[:3]])
            if sub==0:
                traj.append({k:list(d.body(k).xpos*4)+list(d.body(k).xquat) for k in parents})
                states.append(d.qpos.copy())
                if renderer:
                    if label=='finish':
                        from optics import display
                        display(model,d,frames[f]['accessories'])
                    renderer.update_scene(d,camera='walk' if label=='walk' else 'front')
                    sys.stdout.buffer.write(renderer.render().tobytes())
        mj.mj_step2(model,d)
        if step>=0:
            pads=np.zeros(4)
            for ci,c in enumerate(d.contact):
                force=np.zeros(6)
                mj.mj_contactForce(model,d,ci,force)
                for i,g in enumerate(pad_ids):
                    if g in c.geom:pads[i]+=force[0]
            loads=pads.reshape(2,2).sum(axis=1)
            for i,load in enumerate(loads):contact_frames[i]+=int(load>.01)
            if sub==0:
                forces.append(loads)
                detail.append([step*dt,*pads,*np.degrees(d.qpos[arch_q]),*d.ten_length])
    np.savetxt(label+'-arch.csv',detail,delimiter=',',header='time,heelL_N,halluxL_N,heelR_N,halluxR_N,angleL_deg,angleR_deg,tieL_m,tieR_m')
    if label=='finish':
        from optics import attach
        for row,pose in zip(traj,frames):attach(row,pose['accessories'])
    if label=='level4':
        for row,pose in zip(traj,frames):
            for side in 'LR':
                palm='palm'+side
                k='thumb'+side
                local=pose[palm][3:];delta=np.zeros(4)
                mj.mju_mulQuat(delta,np.array(row[palm][3:]),np.array(local)*[1,-1,-1,-1])
                off=np.zeros(3);q=np.zeros(4)
                mj.mju_rotVecQuat(off,np.subtract(pose[k][:3],pose[palm][:3]),delta)
                mj.mju_mulQuat(q,delta,np.array(pose[k][3:7]))
                row[k]=list(off+row[palm][:3])+list(q)+[pose[k][7]]
    json.dump(traj,open(label+'-baked.json','w'))
    np.save(label+'.npy',states)
    np.savetxt(label+'-forces.csv',forces,delimiter=',',header='left_N,right_N')
    st=np.array(stats)
    feet={}
    for k in ['shoeL','shoeR']:
        xyz=np.array([pose[k][:3] for pose in traj])*.25
        planned=np.array([pose[k][:3] for pose in frames[:-1]])*.25
        planted=planned[:,2]<.084
        feet[k]=round(float(np.max(np.linalg.norm((xyz-planned)[planted,:2],axis=1))*1000),2) if planted.any() else None
    res=dict(steps=n*20,sole_steps=contact_frames,contact_pc=round(float(100*np.mean(st[:,0]>0)),1),penetration_mm=round(-float(st[:,1].min())*1000,3),
        peak_rad_s=round(float(st[:,2].max()),2),peak_pelvis_N=round(float(np.linalg.norm(st[:,3:],axis=1).max()),2),stance_error_mm=feet)
    print(label,res,file=sys.stderr,flush=True)
    return res
if __name__=='__main__':
    renderer=mj.Renderer(model,height=480,width=432) if '--video' in sys.argv else None
    labels=[s for s in sys.argv[1:] if not s.startswith('--')] or ['level'+str(i) for i in range(1,8)]+['walk','akimbo','strut','bow','finish','twistHip']
    result=json.load(open('metrics.json')) if Path('metrics.json').exists() else {}
    for label in labels:
        result[label]=simulate(label,data['frames'] if label=='walk' else json.load(open(label+'.json')),renderer)
    if renderer:renderer.close()
    json.dump(result,open('metrics.json','w'),indent=2)
