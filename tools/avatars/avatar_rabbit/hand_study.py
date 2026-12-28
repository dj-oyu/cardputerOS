"""A03 hand study. Run alongside simulate_arms.py with the avatar_rabbit-Final path."""
import json
import sys
from pathlib import Path
import numpy as np
from simulate_arms import simulate


def fingers(grip=1.,curl=None):
    # Local axes: radial, palmar, distal. Lengths are illustration units.
    # CMC, MCP, PIP, DIP, fingertip. Cup the ulnar metacarpals; each
    # ray flexes toward the radial carpus rather than parallel to its peers.
    chains = []
    for x,z,cup,lengths in [(21,38,0,(23,14,11)),(7,40,0,(25,16,11)),
                            (-7,37,2,(23,15,11)),(-21,32,5,(19,12,10))]:
        flex=grip if curl is None else curl[len(chains)]
        chain = [np.array([x*.55,0.,4.]), np.array([x,cup*flex,z])]
        direction = np.array([(x-9)*.17,0.,z])
        direction /= np.linalg.norm(direction)
        for length,angle in zip(lengths,(77,174,237)):
            t = np.deg2rad(angle*flex)
            chain.append(chain[-1]+length*(np.cos(t)*direction+[0,np.sin(t),0]))
        chains.append(chain)
    # Thumb: CMC opposition carries the MCP across the radial edge, then
    # the IP bends over the index/middle phalanges, outside the curled fist.
    thumb = [np.array([20.,6.,5.])]
    for length,start,end in [(25,(1,.1,.6),(14,19,8)),
                             (24,(.7,0,1),(-14,18,10)),
                             (16,(.5,0,1),(-15,1,4))]:
        d = (1-grip)*np.array(start)+grip*np.array(end)
        thumb.append(thumb[-1]+length*d/np.linalg.norm(d))
    return [np.array(c) for c in chains+[thumb]]


def segments(chains,pad=0):
    # Label 0 is palm, 1..4 fingers, 5/6 thumb phalanges. Taper each bone separately.
    yield 0,np.zeros(3),np.array([0,0,20]),17,15
    # The thenar pad spans the carpus and the thumb metacarpal.
    # Give the heel and thumb root one continuous palm surface.
    thumb=chains[4]
    yield 0,np.array([5.,4.,3.]),thumb[1]*.74,15,14
    yield 0,np.array([9.,10.,14.]),thumb[1]+[-6,1,3],14,11
    for j,chain in enumerate(chains):
        radii = (11,10,9,8) if j==4 else (13,10,8,7.5,7)
        if j<4:
            # A fuller central knuckle row rounds the back of a closed hand.
            lift=pad*(1 if j in (1,2) else .28)
            radii=(13,10+lift,8+.68*lift,7.5,7)
        for k,(a,b) in enumerate(zip(chain,chain[1:])):
            label = (4+k if j==4 else j+1) if k else 0
            yield label,a,b,radii[k],radii[k+1]


def trace(mask):
    # Stitch visible depth boundaries, keeping only continuous long strokes.
    adj = {}
    for axis in (0,1):
        starts,ends = mask(axis)
        for a,b in zip(starts,ends):
            a,b=tuple(a),tuple(b)
            adj.setdefault(a,set()).add(b)
            adj.setdefault(b,set()).add(a)
    while adj:
        p=next((k for k,v in adj.items() if len(v)==1),next(iter(adj)))
        pts=[p]
        while p in adj:
            q=adj[p].pop()
            adj[q].remove(p)
            for k in (p,q):
                if not adj[k]:del adj[k]
            pts.append(q)
            p=q
        yield np.array(pts,dtype=float)


def project(chains,rotation,pad=0,tuck=0,split=False,articulated=False,holes=None,winding=None):
    # Orthographic depth in the same view as the rest of the Shapo rig.
    half=116
    depth=np.full((2*half,2*half),-np.inf)
    labels=np.full(depth.shape,-1)
    # Compress the illustrated thenar volume toward the finger row.
    # The skeleton stays unchanged. Most compression is on the dorsal view.
    back=np.clip(-rotation[2,1],0.,1.)
    amount=tuck*(.48+.52*back)
    for tag,a,b,r,s in segments(chains,pad):
        if amount and tag in (0,5,6):
            def tuck_point(p):
                x,y,z=p
                return np.array([x-amount*max(x-13,0)*.42,
                                 y-amount*max(y-13,0)*.34,z])
            a,b=tuck_point(a),tuck_point(b)
            if tag>=5:r,s=r*(1-.13*amount),s*(1-.13*amount)
        a,b=rotation@a,rotation@b
        n=int(np.linalg.norm(b-a)/1.5)+1
        for t in np.linspace(0,1,n+1):
            x,y,z=a+(b-a)*t
            radius=r+(s-r)*t
            x0,y0=int(x+half-radius),int(y+half-radius)
            y1,x1=int(y+half+radius+1),int(x+half+radius+1)
            yy,xx=np.ogrid[y0:y1,x0:x1]
            square=radius**2-(xx-half-x)**2-(yy-half-y)**2
            surface=np.sqrt(np.maximum(0,square))+z
            box=depth[y0:y1,x0:x1]
            visible=(square>=0)&(surface>box)
            box[visible]=surface[visible]
            # Continue the tip contour past the IP joint to avoid a
            # disconnected dash when the thumb is seen edge-on.
            labels[y0:y1,x0:x1][visible]=6 if tag==5 and t>.68 else tag

    # Suppress narrow slivers between fingers in profile. A visible
    # depth discontinuity may still be too narrow for a pen stroke.
    clear=np.ones_like(labels,dtype=bool)
    for offset in ((-3,3) if articulated else (-6,6)):
        for axis in (0,1):
            neighbour=np.roll(labels,offset,axis)
            clear &= (neighbour>=0)&(neighbour<5)

    def paths(kind):
        def edges(axis):
            a,b=(labels[:-1],labels[1:]) if not axis else (labels[:,:-1],labels[:,1:])
            if kind==0:
                take=(a<0)!=(b<0)
            elif kind==5:
                # Keep the tip visible over the palm but never stroke
                # the junction of the proximal thumb and thenar pad.
                take=((a>=5)!=(b>=5))&(a>=0)&(b>=0)
                take &= ((a>0)&(b>0))|(a==6)|(b==6)
            else:
                take=(a>=1)&(b>=1)&(a<5)&(b<5)&(abs(a-b)==1)
                take &= clear[:-1] if not axis else clear[:,:-1]
            y,x=np.where(take)
            p=np.column_stack((x+axis,y+1-axis))
            return p,p+[1-axis,axis]
        for path in sorted(trace(edges),key=len,reverse=True):
            if len(path)<(12 if kind else 30 if holes is not None else 90):continue
            loop=np.array_equal(path[0],path[-1])
            if loop and kind==0 and winding is not None:
                # Keep the first point fixed. Reversing after decimation shifts
                # the five-pixel sample phase and changes the D2 atlas.
                x,y=path.T
                positive=(x[1:]*y[:-1]-y[1:]*x[:-1]).sum()>0
                if positive != (winding=="+"):
                    path=path[::-1]
            if loop:path=path[:-1]
            pad=np.pad(path,((4,4),(0,0)),mode='wrap' if loop else 'edge')
            smooth=sum(pad[i:i+len(path)] for i in range(9))/9-half-.5
            if kind==1:
                # Start at the knuckle and stop before the crease
                # runs down the whole side of a curled finger.
                if smooth[0]@smooth[0]<smooth[-1]@smooth[-1]:
                    smooth=smooth[::-1]
                smooth=smooth[:38 if articulated else 22]
            pts=smooth[::5]
            if not loop:pts=np.vstack((pts,smooth[-1]))
            yield np.round(pts,2).tolist()
    loops=paths(0)
    outline=next(loops)
    if holes is not None:holes.extend(loops)
    thumb=list(paths(5))[:1]
    digits=list(paths(1))[:3]
    if split:return outline,thumb,digits
    return [outline,*thumb,*digits]


def bake(folder,out):
    out.mkdir(parents=True,exist_ok=True)
    poses=[]
    def sample(m,d):
        poses.append([d.body('palm'+s).xmat.copy().reshape(3,3) for s in 'LR'])
    simulate(folder,out/'hand-motion.json',sample)
    ref=Path(__file__).parent/'takes/A03-physics.json'
    assert json.loads(ref.read_text())==json.loads((out/'hand-motion.json').read_text())
    chains=fingers()
    for view in (0,1):
        c,s=np.cos(view*1.04),np.sin(view*1.04)
        camera=np.array([[c,-s,0],[0,0,-1],[-s,-c,0]])
        # Mirror radial direction only. Local -Z follows the hand.
        bases=[[camera@r@np.diag([1-2*j,1,-1]) for j,r in enumerate(pair)] for pair in poses]
        np.save(out/f'axes{view}.npy',bases)
        paths=[[project(chains,r) for r in pair] for pair in bases]
        (out/f'hands{view}.json').write_text(json.dumps(paths,separators=(',',':')))


if __name__=='__main__':
    bake(Path(sys.argv[1]),Path(sys.argv[2]))
