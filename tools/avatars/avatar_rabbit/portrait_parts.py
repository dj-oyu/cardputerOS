"""Run in build/avatar_rabbit after make_parts, contacts and round_study (requires Pillow)."""
import io
import json
import struct
from pathlib import Path
from PIL import Image, ImageDraw
from bake import HERE, rig, Pose
from portrait import DANCES

pack = bytearray()
folds = []
# Use 3 art units per texel. Downsample in premultiplied space.
def part(source, pivot=0j, axis=1, bounds=None):
    paths = []
    coords = []
    for line in source.splitlines():
        fill, stroke, width, count, *tokens = line.split()
        stream = iter(tokens)
        points = []
        def point():
            return (complex(float(next(stream)),float(next(stream)))-pivot)/axis
        for _ in range(int(count)):
            cmd = next(stream)
            if cmd == "Z":
                points.append(points[0])
            elif cmd == "Q":
                a, b, c = points[-1], point(), point()
                for k in range(1, 21):
                    t = k/20
                    points.append((1-t)**2*a+2*t*(1-t)*b+t*t*c)
            else:
                points.append(point())
        coords.extend(points)
        paths.append((int(fill),int(stroke),float(width),points))
    x0 = int(min(z.real for z in coords)) - 12
    y0 = int(min(z.imag for z in coords)) - 12
    w = int((max(z.real for z in coords)-x0+15)/3)
    h = int((max(z.imag for z in coords)-y0+15)/3)
    if bounds is not None:
        x0,y0,w,h = bounds
    img = Image.new("RGBA",(w*6,h*6))
    dc = ImageDraw.Draw(img)
    def rgb(c):
        return (c>>16,c>>8&255,c&255,255)
    for fill,stroke,width,points in paths:
        xy = [(round((p.real-x0)*2),round((p.imag-y0)*2)) for p in points]
        if stroke>=0:
            dc.line(xy, rgb(stroke), round(width*2), joint="curve")
            for x,y in [xy[0],xy[-1]]:
                dc.ellipse((x-width,y-width,x+width,y+width),rgb(stroke))
        if fill>=0:
            dc.polygon(xy,rgb(fill))
    img = img.resize((w,h),Image.Resampling.LANCZOS).convert("RGBa")
    r,g,b,a = img.split()
    pack.extend(struct.pack("<hhHH",2*x0+3*w,2*y0+3*h,w,h))
    pack.extend(Image.merge("RGBA",(b,g,r,a)).tobytes())

def portrait(i,view):
    keys = rig.clothing(rig.projection(i,view),view)
    mat = []
    for j,(z,angle) in enumerate(keys):
        k=rig.parents[j]*4
        axis=rig.unit(angle)
        if j:
            u=complex(*mat[k+2:k+4])
            z=complex(*mat[k:k+2])+z*u
            axis*=u
        mat.extend((*rig.xy(z),*rig.xy(axis)))
    layers={}
    rig.out=io.StringIO()
    def split(name):
        rig.out=layers[name]=io.StringIO()
    rig.figure(view,i,mat,split=split)
    def art(name):
        return layers[name].getvalue()
    head=complex(*mat[44:46])
    axis=complex(*mat[46:48])
    if view==0:
        for j,root in enumerate([109+218j,232+191j]):
            part(art('ear'+str(j)), head+axis*(root-195-381j),complex(*mat[66+4*j:68+4*j]))
    else:
        # Retain the two original collar pins and their separate rotations.
        for name, joint in (("farFold",10),("nearFold",9)):
            k=joint*4
            folds.append((art(name),complex(*mat[k:k+2]),complex(*mat[k+2:k+4])))
    part(art('head'),head,axis)
    part(art('glasses'),complex(*mat[48:50]),axis)
    # Record the gaze cue separately so blinking and expressions remain live.
    for line in art("eyes").splitlines():
        points=list(map(float,line.replace("M","").replace("L","").replace("Z","").split()[4:]))
        center=sum(complex(x,y) for x,y in zip(points[::2],points[1::2]))/(len(points)//2)
        z=(center-head)/axis
        pack.extend(struct.pack("<hh",round(z.real*16),round(z.imag*16)))

def hand(paths,hole=None):
    rig.out=io.StringIO()
    rig.begin()
    rig.hands.soft_outline(paths[0],rig.flat,rig.ink,rig.white,hole)
    for crease in paths[1:]:
        rig.line(4.3,*crease)
    rig.flush()
    part(rig.out.getvalue())

def dance_hands(dances, extra):
    # Reuse the closest D2 contours across the five dances. Sample both
    # sides separately to preserve thumb handedness. No per-frame SD reads.
    takes=[]
    for name in dances:
        if name=="A14":
            takes.extend([(None,None)]*96)
            continue
        frames=json.loads((HERE/"takes"/(name+".json")).read_text())
        paths=json.loads(Path(f"anatomy/round/D2-{name}-0.json").read_text())
        for i,pair in enumerate(paths):
            pose=Pose(name,frames,i,0)
            takes.append((pair,pose))
    codes=bytearray(2*len(takes))
    for j in range(2):
        shapes=[]
        for i,(pair,pose) in enumerate(takes):
            if dances[i//96]=='A15' and j==0:
                continue
            if dances[i//96] in ('A13','A14'):
                continue
            if pose.lock[j]:
                codes[2*i+j]=22+j
                continue
            # Evenly sampled D2 outlines, including thumb projection.
            outline=tuple(v for point in pair[j][0][::4] for v in point)
            shapes.append((i,outline,pair[j],pose.depth[j]>.12))
        # Keep released D2 exemplars stable when appending study clips.
        training=sum(i < len(DANCES)*96 for i,_,_,_ in shapes)
        best=[float("inf")]*len(shapes)
        for k in range(12):
            seed=max(range(training),key=best.__getitem__)
            _,reference,paths,_=shapes[seed]
            hand(paths)
            for n,(i,points,_,behind) in enumerate(shapes):
                error=sum((a-b)**2 for a,b in zip(reference,points,strict=True))
                if error<best[n]:
                    best[n]=error
                    codes[2*i+j]=(76+12*j+k) | (128 if behind else 0)
        if "A13" in dances:
            # Select representative open hands without replacing the shared
            # fists. A fixed vector of samples keeps contour lengths comparable.
            from round_study import sample
            start=dances.index("A13")*96
            frames=takes[start:start+96]
            rings=[sample(pair[j][0]) for pair,_ in frames]
            errors=[float("inf")]*96
            for _ in range(12):
                seed=max(range(96),key=errors.__getitem__)
                if errors[seed]<1:break
                index=100+len(extra)
                extra.append(frames[seed][0][j])
                for n,ring in enumerate(rings):
                    error=((rings[seed]-ring)**2).sum()
                    if error<errors[n]:
                        errors[n]=error
                        codes[2*(start+n)+j]=index | (128 if frames[n][1].depth[j]>.12 else 0)
    if "A14" in dances:
        # Two side-on blade hands. Use the wrist bones for all 96 angles.
        import numpy as np
        from hand_study import fingers, project
        start=dances.index("A14")*96
        chains=fingers(0.)
        chains[4][:,0]*=.64
        for j,sign in enumerate((-1,1)):
            index=100+len(extra)
            assert index<128
            codes[2*start+j:2*(start+96)+j:2]=bytes([index])*96
            axes=np.array([[0,0,sign],[.28,.96,0],[.96,-.28,0]])
            extra.append(project(chains,axes,articulated=True))
    if "A15" in dances:
        # One open hand for the entire fixed-point exercise.
        from math import sin,cos
        from hand_study import fingers,project
        import numpy as np
        start=dances.index("A15")*96
        index=100+len(extra)
        assert index<128
        codes[2*start:2*(start+96):2]=bytes([index])*96
        c,s=cos(.24),sin(.24)
        a,b=cos(.32),sin(.32)
        axes=np.array([[c,-s*b,-s*a],[-s,-c*b,-c*a],[0,a,-b]])
        chains=fingers(0.)
        for ray,spread in zip(chains[:4],(.12,.04,-.04,-.12)):
            ray[2:,0]+=spread*(ray[2:,2]-ray[1,2])
        extra.append(project(chains,axes,articulated=True))
    return codes

def shirt():
    # Rest coordinates shared with the rib, lumbar and hip mesh in avatar_rabbit.js.
    rig.out=io.StringIO()
    rig.begin()
    for name in ("waist","chest","shirt-front"):
        rig.part(name)
    pocket=249+550j
    rig.pen.pen_shape(1)
    rig.flush(pocket+5+1j)
    rig.pen.pocket_shape(1)
    rig.flush(pocket)
    hip=203+664j
    rig.pen.belt_shape(0)
    rig.flush(hip)
    rig.pen.buckle_shape(0)
    rig.flush(hip+11+4j)
    part(rig.out.getvalue())

def upper_arm():
    # One texture for both arms. The first and last fifths are round
    # joint caps. Only the three middle cells stretch with the bone.
    rig.out=io.StringIO()
    rig.begin()
    band=rig.LimbBand(0,126,.52,158,29)
    rig.pen.cap((0,0),(126,0),30,30,rig.ink)
    rig.flush()
    rig.pen.sleeve_shape(band)
    rig.pen.piping_shape(band)
    rig.pen.upper_arm_shape(band)
    rig.flush(band.center)
    part(rig.out.getvalue(), bounds=(-42,-42,70,28))

def build(dances=DANCES, wall=None):
    pack.clear()
    folds.clear()
    data=json.loads(Path("anatomy/contacts.json").read_text())
    def anchors(pairs):
        return [[dict(offset=h["offset"],tip=h["tip"]) for h in pair] for pair in pairs]
    (HERE/"anchors.json").write_text(json.dumps({k:anchors(data[k]) for k in ("orbit","waist")},separators=(",",":"))+"\n",newline="\n")
    rig.contacts=data
    rig.origin,rig.scale=0j,1
    rig.orbit=True
    for i in [0,10,13,15,17,19,21,23,26,32]:
        portrait(i,rig.camera(i))
    for pair in data["waist"]:
        for h in pair:
            hand(h["paths"],h.get("hole"))
    for i in (8,10,12,14,16,18,20,23):
        h=data["orbit"][i][0]
        hand(h["paths"],h.get("hole"))
    fists=json.loads(Path("anatomy/round/D2-0.json").read_text())
    for i in range(0,24,3):
        for h in fists[i]:
            hand(h)
    shirt()
    for name in ("collar-right","collar-left"):
        rig.out=io.StringIO()
        rig.emit(rig.pieces[name]["paths"])
        part(rig.out.getvalue())
    for r,h,color in ((12,10,rig.ink),(12,15,rig.ink),(8,7,rig.red),(5.7,9.8,rig.ink)):
        rig.out=io.StringIO()
        rig.begin()
        rig.oval(0,0,r,h,color)
        rig.flush()
        part(rig.out.getvalue())
    upper_arm()
    for fold in folds:
        part(*fold)
    extra=[]
    codes=dance_hands(dances,extra)
    pack.extend(codes)
    if wall:
        # Both wall hands are always in front. All eight bits index art.
        cues=(wall/'A15.cues').read_bytes()
        if len(cues)!=384 or min(cues)!=100 or max(cues)!=109:
            raise ValueError('Invalid A15 wall grips')
        pack.extend(code+len(extra) for code in cues)
    for paths in extra:hand(paths)
    if wall:
        pack.extend((wall/'A15.sprites').read_bytes())
    return pack

if __name__=="__main__":
    (HERE.parents[2]/"examples/zclaw/avatar/layers/avatar_rabbit.parts").write_bytes(build())
    print(len(pack))
