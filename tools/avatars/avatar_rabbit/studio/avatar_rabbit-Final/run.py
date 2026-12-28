"""avatar_rabbit movement laboratory. Python 3.11 with mujoco 4.2 and numpy."""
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
    root=X.Element('mujoco',model='avatar_rabbit')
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
    X.ElementTree(root).write('avatar_rabbit.xml')
def shoulder_model():
    """A14 only. Two tensile paths per side on the existing shoulder girdle."""
    tree=X.parse('avatar_rabbit.xml')
    root=tree.getroot()
    # Separate lateral bending at the thorax from skull orientation.
    chest=root.find(".//body[@name='body']")
    skull=chest.find("body[@name='neck']")
    offset=np.fromstring(skull.get('pos'),sep=' ')
    chest.remove(skull)
    cervical=X.SubElement(chest,'body',name='cervical',pos=vec(offset-[0,0,.105]))
    X.SubElement(cervical,'joint',name='cervical',type='hinge',axis='0 1 0',
                 range='-.36 .36',armature='.002',damping='.08')
    X.SubElement(cervical,'inertial',pos='0 0 .05',mass='.10',diaginertia='.001 .001 .001')
    skull.set('pos','0 0 .105')
    cervical.append(skull)
    actuators=X.SubElement(root,'actuator')
    for side,sign in [('L',-1),('R',1)]:
        # Scaled landmarks on the stylized rig, in local metres. The scap
        # body represents the clavicle and scapula as one rigid segment.
        for name,prox,dist,force in [
            ('levator',(.022,.024,.091),(.041,.044,.026),27),
            ('trapezius',(.035,.042,.034),(.102,.008,0),40)]:
            key=name+side
            path=X.SubElement(root.find('tendon'),'spatial',name=key,width='.002',rgba='0 0 0 0')
            origin='cervical' if name=='levator' else 'neck'
            for body,point in [(origin,prox),('scap'+side,dist)]:
                site=key+body
                x,y,z=point
                X.SubElement(root.find(f".//body[@name='{body}']"),'site',name=site,
                             pos=vec([x*sign,y,z]),size='.002',rgba='0 0 0 0')
                X.SubElement(path,'site',site=site)
            # Shortening force only. MuJoCo computes both moment arms.
            X.SubElement(actuators,'general',name=key,tendon=key,gear=str(-force),
                         dyntype='filterexact',dynprm='.018',ctrlrange='0 1')
    tree.write('a14-muscles.xml')
    return mj.MjModel.from_xml_path('a14-muscles.xml')


if '--build' in sys.argv:build()
model=mj.MjModel.from_xml_path('avatar_rabbit.xml')
dt=model.opt.timestep
def angles(frame,model):
    arr=model.qpos0.copy()
    for k,par in parents.items():
        if k.startswith('shaft'):continue
        if k.startswith('toe'):continue
        a=model.joint(k).qposadr[0]
        q=relative(frame,k)
        if par:arr[a:a+4]=q[3:]
        else:arr[:7]=q
    return arr
def simulate(label,frames,renderer,model=model,dual_pin=False,support=None):
    if label=='level14':
        pulls=[]
        shoulder_q=[model.joint('scap'+side).qposadr[0] for side in 'LR']
    d=mj.MjData(model)
    path=np.array([angles(v,model) for v in frames])
    vel=np.zeros((len(path),model.nv))
    for j in range(len(path)-1):mj.mj_differentiatePos(model,vel[j],1/24,path[j],path[j+1])
    d.qpos[:]=path[0]
    w=np.full(model.nv,75.)
    w[:6]=60.
    for k in ['earL','earR']:
        i=model.joint(k).dofadr[0];w[i:i+3]=17
    if label=='level1':w[6:]=88
    if label=='level15':
        # The pinned hand must also support the weight of its parent chain.
        for link in ('pelvis','lumbar','thoracic','body','scapL','armL','foreL','palmL'):
            joint=model.joint(link)
            i=joint.dofadr[0]
            w[i:i+(6 if link=='pelvis' else 3)]=165.
        if dual_pin:
            for name in ('scapR','armR','foreR','palmR'):
                i=model.joint(name).dofadr[0]
                w[i:i+3]=165.
    if label=='level14':
        # Stabilize the head about neutral while allowing lateral yielding.
        w[:6]=110
        for link in ('lumbar','body'):
            i=model.joint(link).dofadr[0]
            w[i:i+3]=150
        w[model.joint('cervical').dofadr[0]]=36
        w[model.joint('neck').dofadr[0]+1]=37
        for side in 'LR':
            i=model.joint('scap'+side).dofadr[0]
            w[i:i+3]=235
            for link in ('arm','fore','palm'):
                i=model.joint(link+side).dofadr[0]
                w[i:i+3]=235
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
    if support:
        gains=np.tile(w,(n,1))
        for i in range(n):
            for name,hz in support(i):
                a=model.joint(name).dofadr[0]
                gains[i,a:a+3]=hz
    for step in range(-n*20 if label not in ('walk','strut','finish') else -100,n*20):
        f=step//20%n if step>=0 or label not in ('walk','strut','finish') else 0
        sub=step%20
        if support:
            w=gains[f]+(gains[(f+1)%n]-gains[f])*(sub/20)
        idle=step<0 and label in ('walk','strut','finish')
        target=path[f].copy()
        v=vel[f] if not idle else vel[-1]
        mj.mj_integratePos(model,target,v,sub*dt)
        if label=='level14':
            # Shoulder drive recruits the two paths. Never prescribe roll.
            # Recruit ahead of the shoulder beat to allow activation and
            # inertial lag (40 simulation steps, 83.3 ms at 480 Hz).
            lead,phase=divmod((step+40)%(20*n),20)
            q=path[lead].copy()
            mj.mj_integratePos(model,q,vel[lead],phase*dt)
            for j,a in enumerate(shoulder_q):
                lift=.473*(1-2*j)*2*q[a]*q[a+2]+.13
                d.ctrl[2*j:2*j+2]=np.clip(lift/.28,0,1) if '--no-pull' not in sys.argv else 0
        mj.mj_step1(model,d)
        mj.mj_differentiatePos(model,e,1,d.qpos,target)
        # Mass-weighted PD, including a virtual six-axis support at the pelvis.
        mj.mj_mulM(model,d,d.qfrc_applied,w*w*e+1.76*w*(v-d.qvel))
        d.qfrc_applied[arch_dof]=0
        if label in ('level1','level2','level3','twistHip','akimbo','bow','level13','level14','level15'):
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
            if label=='level14':
                pulls.append([step*dt,*d.actuator_force,*d.ten_length[2:],
                              d.qfrc_actuator[model.joint('cervical').dofadr[0]]])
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
                detail.append([step*dt,*pads,*np.degrees(d.qpos[arch_q]),*d.ten_length[:2]])
    np.savetxt(label+'-arch.csv',detail,delimiter=',',header='time,heelL_N,halluxL_N,heelR_N,halluxR_N,angleL_deg,angleR_deg,tieL_m,tieR_m')
    if label=='level14':
        np.savetxt('level14-pull.csv',pulls,delimiter=',',
                   header='s,activationLevL,activationTrapL,activationLevR,activationTrapR,lenLevL,lenTrapL,lenLevR,lenTrapR,neck_Nm')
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
    if label=='level13':
        # Lock the settled sample before deriving the D2 grips and body rig.
        for start in range(6,n,24):
            traj[start:start+4]=[traj[start]]*4
            states[start:start+4]=[states[start]]*4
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
    from contextlib import nullcontext
    labels=[s for s in sys.argv[1:] if not s.startswith('--')] or ['level'+str(i) for i in range(1,8)]+['walk','akimbo','strut','bow','finish','twistHip']
    result=json.load(open('metrics.json')) if Path('metrics.json').exists() else {}
    for label in labels:
        active=shoulder_model() if label=='level14' else model
        with (mj.Renderer(active,height=480,width=432) if '--video' in sys.argv else nullcontext()) as renderer:
            result[label]=simulate(label,data['frames'] if label=='walk' else json.load(open(label+'.json')),renderer,active)
    json.dump(result,open('metrics.json','w'),indent=2)
