"""Explore soft tissue and stroke simplification using cached MuJoCo axes."""
import csv
from itertools import product
import json
from pathlib import Path
import sys
import numpy as np
from hand_study import fingers, project

# Knuckle lift, contour filter width, radial fullness, finger stroke fraction.
styles = {
    'A0': (0,0,0,1), 'A1': (0,5,0,1), 'A2': (0,10,0,1), 'A3': (0,16,0,1),
    'B1': (2,5,1,1), 'B2': (4,9,1,.8), 'B3': (6,13,1,.6),
    'C1': (0,8,3,.8), 'C2': (2,12,4,.6), 'C3': (4,16,5,.45),
}


def sample(path):
    p=np.array(path+[path[0]])
    t=np.r_[0,np.cumsum(np.linalg.norm(np.diff(p,axis=0),axis=1))]
    return np.stack([np.interp(np.arange(64)*t[-1]/64,t,a) for a in p.T],axis=-1)


def area(p):
    x,y=p[...,0],p[...,1]
    return .5*abs(np.sum(x*np.roll(y,1,-1)-y*np.roll(x,1,-1),axis=-1))


def soften(p,width,fullness):
    # Periodic Gaussian on arc length. Restore area after rounding the
    # corners and taper the extra volume out at the wrist.
    if not width:return p
    k=np.fft.rfftfreq(p.shape[-2],d=3.5)
    filt=np.exp(-.5*(2*np.pi*width*k)**2)
    q=np.fft.irfft(np.fft.rfft(p,axis=-2)*filt[:,None],axis=-2)
    c=q.mean(axis=-2,keepdims=True)
    scale=np.sqrt(area(p)/area(q))[...,None,None]
    weight=np.clip((np.linalg.norm(q,axis=-1,keepdims=True)-15)/24,0,1)
    return c+(q-c)*(scale+weight*fullness/34)


def apply(paths,style):
    _,width,extra,fraction=style
    if not width:return paths
    outline=soften(sample(paths[0]),width,extra)
    result=[np.round(outline,2).tolist()]
    for crease in paths[1:]:
        p=np.array(crease)
        # Leave the long contour of the opposable thumb intact.
        if len(p)<=6:
            p=p[0]+fraction*(p-p[0])
        result.append(np.round(p,2).tolist())
    return result


# B2 fingers with A1 smoothing around the thumb. Only the rendered
# tissue is tucked. Do not change joint angles or the wrist transform.
hybrids={'D1':0.,'D2':.65,'D3':1.,'D4':1.35,'D5':1.,'D6':1.35}


# Two contour directions per frame, in the approved hand study's L/R order.
windings=json.loads(Path(__file__).with_name('winding.json').read_text())


def hybrid(chains,r,name,winding=None):
    tuck=hybrids[name]
    contour,thumb,digits=project(chains,r,4,tuck,split=True,winding=winding)
    p=sample(contour)
    # The silhouette can cross the thumb tip even from behind the hand.
    # Localize the change to the projected thumb, not one screen side.
    centers=chains[4]@r[:2].T
    d=np.linalg.norm(p[:,None,:]-centers[None,:,:],axis=2).min(axis=1)
    w=np.clip((30-d)/18,0,1)[:,None]
    w=w*w*(3-2*w)
    outline=(1-w)*soften(p,9,1)+w*soften(p,5,0)
    if name in ('D5','D6'):
        # Use A1 crease visibility at the thumb. Keep the depth order
        # before stylization: compressing surfaces can bury a fingertip.
        projected,thumb,digits=project(chains,r,0,split=True)
        def transfer(stroke):
            pts=np.array(stroke)
            # Map visible detail into the tucked silhouette along rays
            # from the palm center. Interior marks move less than the rim.
            origin=(r@np.array([0.,9.,21.]))[:2]
            q=pts-origin
            direction=q/np.maximum(.1,np.linalg.norm(q,axis=1,keepdims=True))
            old=source-origin
            new=outline-origin
            radius=(direction@old.T).max(axis=1,keepdims=True)
            ratio=(direction@new.T).max(axis=1,keepdims=True)/radius
            weight=np.clip(np.linalg.norm(q,axis=1,keepdims=True)/radius,0,1)
            return np.round(pts+q*(ratio-1)*weight,2).tolist()
        source=soften(sample(projected),5,0)
        thumb=[transfer(stroke) for stroke in thumb]
        digits=[transfer(stroke) for stroke in digits]
    strokes=apply([contour,*digits],styles['B2'])[1:]
    return [np.round(outline,2).tolist(),*thumb,*strokes]


def sweep(root):
    out=root/'round'
    out.mkdir(exist_ok=True)
    chains=fingers()
    axes=np.load(root/'axes0.npy'),np.load(root/'axes1.npy')
    base=None
    with (out/'metrics.csv').open('w',newline='') as fp:
        report=csv.writer(fp)
        report.writerow(['pad','width','extra','corner95_deg','area_ratio','rms_shift'])
        for pad in (0,1,2,3,4,5,6):
            groups=[[[project(chains,r,pad) for r in pair] for pair in view[:24]] for view in axes]
            p=np.stack([sample(hand[0]) for group in groups for pair in group for hand in pair])
            if base is None:base=area(p)
            for width,extra in product((0,3,5,7,8,9,10,12,13,16,19),range(6)):
                if not width and extra:continue
                q=soften(p,width,extra)
                d=np.roll(q,-1,axis=1)-q
                a=np.arctan2(d[...,1],d[...,0])
                diff=np.roll(a,-1,axis=1)-a
                turn=np.abs(np.degrees(np.arctan2(np.sin(diff),np.cos(diff))))
                report.writerow([pad,width,extra,round(np.percentile(turn,95),2),
                                 round(np.mean(area(q)/base),3),round(np.mean((q-p)**2)**.5,2)])
            for name,style in styles.items():
                if style[0]==pad:
                    data=[[[apply(h,style) for h in pair] for pair in view] for view in groups]
                    (out/(name+'.json')).write_text(json.dumps(data,separators=(',',':')))


def export(root,name):
    style=styles.get(name)
    chains=fingers()
    out=root/'round'
    out.mkdir(exist_ok=True)
    for view in (0,1):
        axes=np.load(root/f'axes{view}.npy')
        order=windings.get(f'{name}-{view}')
        def render(r,i):
            if name in hybrids:return hybrid(chains,r,name,order[i] if order else None)
            return apply(project(chains,r,style[0]),style)
        paths=[[render(r,2*i+j) for j,r in enumerate(pair)] for i,pair in enumerate(axes)]
        (out/f'{name}-{view}.json').write_text(json.dumps(paths,separators=(',',':')))


def wrist_frames(frames,side, fresno=False):
    """Forearm roll about the actual link, with a compliant wrist."""
    from simulate_arms import smooth
    import mujoco as mj
    sign=1 if side=='L' else -1
    targets=[]
    axes=[]
    for f in frames:
        elbow=np.array(f['fore'+side][:3])
        d=np.array(f['palm'+side][:3])-elbow
        u=elbow-np.array(f['arm'+side][:3])
        d/=np.linalg.norm(d)
        u/=np.linalg.norm(u)
        extension=u@d
        straight=smooth((extension-.29)/.68)
        raised=smooth((d[2]-.32)/.60)*smooth((.08-extension)/.38)
        mat=np.empty(9)
        mj.mju_quat2Mat(mat,np.array(f['body'][3:7]))
        normal=sign*mat.reshape(3,3)[:,0]
        if fresno:
            # Pronate as the forearm rises, then keep the palm toward the floor.
            blend=smooth((d[2]+.85)/.70)
            normal=(1-blend)*normal+blend*np.array([0.,0.,-1.])
        normal-=d*(normal@d)
        normal/=np.linalg.norm(normal)
        radial=sign*np.cross(d,normal)
        axes.append(np.stack([radial,normal,d],axis=1))
        if fresno:
            # Flex toward the palm as the arm extends. Positive b turns
            # the distal axis toward the local palmar axis in the D2 basis.
            targets.append(np.deg2rad([0., 35*blend, 0.]))
            continue
        targets.append(np.deg2rad([52*straight-22*raised*(1-straight),
                                   5+10*raised,6*straight-3*raised]))
    # Settle over one cycle. The palm follows roll, not a screen angle.
    state=targets[0].copy()
    velocity=np.zeros(3)
    omega=np.array([32.,23.,23.])
    result=[]
    for i in range(-len(frames),len(frames)):
        for step in range(8):
            t=(step+1)/8
            target=targets[(i-1)%len(frames)]*(1-t)+targets[i]*t
            velocity+=(omega**2*(target-state)-1.7*omega*velocity)/192
            state+=velocity/192
        if i<0:continue
        a,b,c=targets[i] if fresno else state
        a,c=-a,-c
        co,si=np.cos(a),np.sin(a)
        base=axes[i]@np.array([[co,si,0],[-si,co,0],[0,0,1]])
        cb,sb=np.cos(b),np.sin(b)
        cc,sc=np.cos(c),np.sin(c)
        result.append(base@np.array([[cc,0,sc],[-sb*sc,cb,sb*cc],[-cb*sc,-sb,cb*cc]]))
    return result


def dance_export(folder,root,name='D2',studies=None):
    """Solve each take on its own arm trajectory."""
    from extract import takes
    if studies is None:export(root,name)
    for clip,take in (takes if studies is None else studies).items():
        if clip in ('A03','A11','A14'):continue
        chains=fingers()
        if clip=='A13':
            # Loose open hand. Slightly more curl on the two shorter fingers.
            chains=fingers(0.,curl=(.085,.10,.125,.16))
            for ray,spread in zip(chains[:4],(.15,.045,-.04,-.14)):
                ray[2:,0]+=spread*(ray[2:,2]-ray[1,2])
            chains[4][:,0]*=.76
        frames=json.loads((folder/(take+'-baked.json')).read_text())
        keys=json.loads((Path(__file__).parent/'takes'/(clip+'.json')).read_text())
        wrists=[wrist_frames(frames,side,clip=='A13') for side in 'LR']
        for v in (0,1):
            c,s=np.cos(v*1.04),np.sin(v*1.04)
            camera=np.array([[c,-s,0],[0,0,-1],[-s,-c,0]])
            paths=[]
            order=windings.get(f'{name}-{clip}-{v}')
            for i,(frame,key) in enumerate(zip(frames,keys,strict=True)):
                pair=[]
                for j,side in enumerate('LR'):
                    if clip=='A02B' and j==1:
                        pair.append(None)
                        continue
                    hand=frame['palm'+side]
                    if not np.allclose(hand[:3],key['palm'+side][:3],atol=6e-6,rtol=0):
                        raise ValueError(f'{clip} palm data mismatch')
                    r=camera@wrists[j][i]
                    # New takes use a fixed winding per hand so the selection
                    # metric compares the same contour samples across frames.
                    direction = order[2*i+j] if order else ("-" if j==0 else "+")
                    if clip=='A13':
                        pair.append(project(chains,r,articulated=True,winding=direction))
                    else:
                        pair.append(hybrid(chains,r,name,direction))
                paths.append(pair)
            (root/'round'/f'{name}-{clip}-{v}.json').write_text(json.dumps(paths,separators=(',',':')))


if __name__=='__main__':
    root=Path(sys.argv[1])
    if len(sys.argv)==2:sweep(root)
    elif sys.argv[2]=='--dance':dance_export(Path(sys.argv[3]),root)
    else:
        for name in sys.argv[2:]:export(root,name)
