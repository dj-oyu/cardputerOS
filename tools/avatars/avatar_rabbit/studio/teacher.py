import bpy as b,os,math as m
from mathutils import Vector,Euler
from math import sin,cos,pi
b.ops.wm.open_mainfile(filepath=os.path.abspath("avatar_rabbit-Dance.blend"))
sc=b.context.scene
O=b.data.objects
root,neck,left,right=[next(o for o in O if o.name.startswith(n+" •")) for n in ["00","01","03","04"]]
blue,white,red,pure,ice=[next(mat for mat in b.data.materials if mat.name.startswith(n)) for n in ["Ultramarine","Porcelain","Vermilion","Silk","Cerulean"]]
rig={s:[O[k+" "+side] for k in ["Shoulder","Elbow","Wrist","Thigh","Sock","Sneaker"]] for s,side in [(-1,"L"),(1,"R")]}
import json
from pathlib import Path
from mathutils import Matrix,Quaternion
from collections import defaultdict
out=Path('avatar_rabbit-Final')
(out/'meshes').mkdir(parents=True,exist_ok=True)
waist=b.data.objects.new('Pelvis',None);sc.collection.objects.link(waist)
waist.location=root.location
# Tail and two overlapping shorts lobes move with the transverse pelvic axis.
def volume(name,xyz,scale,mat):
    b.ops.mesh.primitive_uv_sphere_add(segments=32,ring_count=18)
    ob=b.context.object;ob.name=name;ob.parent=waist;ob.location=xyz;ob.scale=scale
    ob.data.materials.append(mat)
    for p in ob.data.polygons:p.use_smooth=True
    return ob
def band(name,xyz,scale,mat):
    b.ops.mesh.primitive_cylinder_add(vertices=48,radius=1,depth=2)
    ob=b.context.object;ob.name=name;ob.parent=waist;ob.location=xyz;ob.scale=scale
    ob.data.materials.append(mat)
    mod=ob.modifiers.new('Piping','BEVEL');mod.width=.07;mod.segments=3
    return ob
O['Pullover'].scale=(.94,.94,.84)
O['Pullover'].location.z=.19
O['Shorts'].parent=waist;O['Shorts'].location.z=.083;O['Shorts'].scale=(.725,.536,.32)
O['Puff tail'].parent=waist
O['Hem'].parent=waist;O['Hem'].location.z=.163;O['Hem'].scale=(.847,.651,.86)

band('Waistband',(0,0,.107),(.79,.55,.087),blue)
volume('Enamel buckle',(0,-.558,.11),(.102,.045,.078),red)
for side in [-1,1]:
    volume('Hip panel',(.331*side,0,-.021),(.38,.499,.33),blue)
    band('Leg opening',(.351*side,-.014,-.19),(.316,.431,.084),blue)
    band('Leg piping',(.351*side,-.014,-.261),(.301,.403,.026),pure)
def spine(rot,legrot):
    waist.location=root.location
    setpose(waist,legrot)
    setpose(root,rot)
    pivot=Vector((0,0,.225))
    root.location=waist.location+legrot@pivot-rot@pivot
# One continuous shirt stand and two folded point collars.
for ob in list(O):
    if ob.name.startswith('Peter Pan collar'):b.data.objects.remove(ob,do_unlink=True)
def tailoring(name,points,faces):
    mesh=b.data.meshes.new(name);mesh.from_pydata(points,[],faces);mesh.update()
    ob=b.data.objects.new(name,mesh);sc.collection.objects.link(ob)
    ob.parent=root;mesh.materials.append(pure)
    solid=ob.modifiers.new('Cotton','SOLIDIFY');solid.thickness=.026
    edge=ob.modifiers.new('Seam','BEVEL');edge.width=.014;edge.segments=3
    return ob
# Single split tube: inside stand -> rolled upper edge -> outside fall.
# u runs from one cut edge around the nape to the opposite edge.
# v follows the cloth, maintaining a rounded turn at every station.
cloth=pure.copy();cloth.name='Cotton poplin'
cloth.node_tree.nodes.get('Principled BSDF').inputs['Base Color'].default_value=(.835,.89,.99,1)
def collar_surface(fold):
    verts=[]
    for i in range(97):
        u=i/96
        a=(u-.5)*(2*pi-.27)+pi
        side=1 if i<48 else -1
        front=max(0,cos(a))
        tip=max(0,1-min(i,96-i)/9)**1.35
        z=1.698-.086*front**3
        R=.318
        radius=.041
        rows=[(-.215,0,0),(-.172,0,0),(-.069,0,0),(-.011,0,0)]
        ang=fold*(pi-.27-.21*front)
        for j in range(9):
            phi=ang*j/8
            rows.append((radius*sin(phi)+(1-fold)*radius*j*pi/8,radius*(1-cos(phi)),0))
        length=.259+.048*front+.113*tip
        for j in range(1,11):
            q=j/10
            rows.append((radius*sin(ang)+(1-fold)*radius*pi/8+length*q*cos(ang),
                         radius*(1-cos(ang))+length*q*sin(ang)-fold*.053*q*q,
                         q))
        for dz,dr,q in rows:
            # Diagonal spread of the front edges; still cut from the same band.
            theta=a+side*tip*q*.277
            rad=R+dr
            if dz<0 and not q:rad-=dz*.15
            x=rad*sin(theta)
            y=-rad*cos(theta)
            if q:y-=fold*q*front*.016
            verts.append((x,y,z+dz))
    return verts
nv=23
panels=[]
for i in range(96):
    for j in range(nv-1):
        k=i*nv+j
        panels.append((k,k+1,k+1+nv,k+nv))
collar=tailoring('Collar | cut and folded',collar_surface(1),panels)
collar.data.materials[0]=cloth
for poly in collar.data.polygons:poly.use_smooth=True
collar.modifiers['Cotton'].thickness=.014
collar.modifiers['Cotton'].offset=0
collar.modifiers['Seam'].width=.004
collar.modifiers['Seam'].limit_method='ANGLE'
collar.shape_key_add(name='Folded')
for step in [3,2,1,0]:
    key=collar.shape_key_add(name='Fold %d percent'%(step*25))
    for v,co in zip(key.data,collar_surface(step/4)):v.co=co
# Shirt front under the opening. The facing follows the chest to the first button.
sections=[(1.623,.108,.336),(1.54,.153,.36),(1.445,.226,.391),(1.36,.236,.415),(1.20,.143,.465),(1.02,.018,.49)]
pts=[]
for z,w,d in sections:
    for i in range(-5,6):
        x=w*i/5
        pts.append((x,-d+x*x*.36,z))
panel=tailoring('Shirt | inset',pts,[(k,k+11,k+12,k+1) for k in range(55) if k%11!=10])
panel.modifiers['Cotton'].thickness=.01
for poly in panel.data.polygons:poly.use_smooth=True
def placket():
    v=[]
    for z,w,d in sections:
        for s in [-1,1]:v.append((s*min(.048,w),-d-.011,z))
    o=tailoring('Shirt | placket',v,[(i,i+2,i+3,i+1) for i in range(0,10,2)])
    o.modifiers['Cotton'].thickness=.009
placket()
for z,d in [(1.546,.381),(1.254,.468)]:
    stud=volume('Pearl stud',(0,-d,z),(.032,.019,.032),blue)
    stud.parent=root
volume('Neck core',(0,0,1.635),(.259,.26,.294),white).parent=root
root['character']='avatar_rabbit'
root['gender']='female'
# Teacher proportions. Keep the same eye and ear pivots, but shorten the head unit.
sc.frame_set(1)
for ob in list(sc.objects):
    if ob.animation_data:ob.animation_data_clear()
root.location=(0,0,2.07)
waist.location=root.location
neck.location.z=1.78
neck.scale=(.75,)*3
O['02 • Face'].location.z=.705
for ob in list(root.children):
    if ob.name.startswith(('Point collar','Collar stand','Shirt front')):
        ob.location.z+=.314
        ob.scale.x=.94
        ob.scale.y=.86
    if ob.name.startswith('Button'):
        ob.location.y=-.456
        ob.location.z+=.275
O['Neck core'].location.z=1.60
O['Neck core'].scale=(.277,.284,.31)
# Tapered cardigan. Narrow the waist, retain the shoulder seam.
sweater=O['Pullover']
sweater.scale=(1,1,1);sweater.location=(0,0,.15)
for v in sweater.data.vertices:
    z=v.co.z
    v.co.x*=.727+.235*min(1,z)
    v.co.y*=.785+.059*min(1,z)
    v.co.z*=1.12
for side,(upper,lower,hand,thigh,shin,shoe) in rig.items():
    upper.location=(side*.604,0,1.29)
    lower.location.z=-.734;hand.location.z=-.707
    for ob in upper.children:
        if ob.type=='MESH':
            ob.scale.x*=.89;ob.scale.y*=.89
            if ob.name.startswith('Short sleeve'):ob.scale.z=1.50
            if ob.name.startswith('Trim'):ob.location.z=-.6
    for ob in lower.children:
        if ob.type=='MESH':ob.scale=(.95,.95,1.49)
    hand.scale=(.852,)*3
    thigh.scale=(1.06,1.06,.884/.49)
    shin.scale=(.96,.96,.996/.49)
    thigh.location=(side*.455,0,2.05)
    shin.location=(side*.37,-.24,1.236)
    thigh.rotation_quaternion=(1,0,0,0)
    shin.rotation_quaternion=(1,0,0,0)
    shoe.location=(side*.43,0,0)
    shoe.rotation_euler=(0,0,0)
# A-line skirt with a pressed pleat and narrow white piping.
navy=blue.copy();navy.name='School ink';navy.diffuse_color=(.012,.023,.155,1)
navy.node_tree.nodes.get('Principled BSDF').inputs['Base Color'].default_value=navy.diffuse_color
for ob in list(waist.children):
    if ob.name.startswith(('Hip panel','Leg opening','Leg piping','Shorts')):
        b.data.objects.remove(ob,do_unlink=True)
O['Hem'].scale=(.756,.562,.93)
O['Waistband'].scale=(.646,.487,.109)
O['Enamel buckle'].location=(0,-.491,.11)
O['Enamel buckle'].scale=(.072,.036,.06)
def hem(name,rings,mat):
    pts=[];faces=[];n=96
    for j,(z,w,d,fold) in enumerate(rings):
        for i in range(n):
            a=i*2*pi/n
            u=1+fold*cos(12*a)
            pts.append((w*sin(a)*u,-d*cos(a)*u,z))
            if j:
                e=j*n+i;f=j*n+(i+1)%n
                faces.append((e,f,f-n,e-n))
    ob=tailoring(name,pts,faces);ob.parent=waist
    ob.data.materials[0]=mat
    for poly in ob.data.polygons:poly.use_smooth=True
    ob.modifiers['Seam'].width=.004
    return ob
# Continuous iliac silhouette from waistband to the outside of both sockets.
basin=hem('Yoke',[(.185,.50,.38,0),(.146,.643,.456,0),(.097,.708,.486,0),
    (.036,.779,.505,0),(-.06,.843,.51,0),(-.143,.871,.504,0),
    (-.212,.877,.49,0),(-.303,.854,.462,0),(-.379,.768,.411,0),
    (-.412,.41,.305,0),(-.424,.04,.03,0)],navy)
for v in basin.data.vertices:
    v.co.z+=.104*max(0,(-v.co.z-.15)/.24)**2*(1-min(1,abs(v.co.x)/.63))
for side in [-1,1]:
    leg=rig[side][3]
    cuff=volume('Culotte', (0,0,-.092),(.333,.397,.221),navy)
    cuff.parent=leg
    band('Flared hem',(0,0,-.208),(.332,.42,.081),navy).parent=leg
    band('White cuff',(0,0,-.249),(.334,.421,.009),pure).parent=leg
    leg.data.materials[0]=pure
    rig[side][4].data.materials[0]=pure
    for ob in (leg,rig[side][4]):
        for v in ob.data.vertices:
            if v.co.z>0:v.co.z*=.5
            if v.co.z<-.49:v.co.z=-.49+(v.co.z+.49)*.5
# Pencil peeking from a small patch pocket.
pocket=tailoring('Pocket',[(.208,-.46,.85),(.487,-.36,.85),(.487,-.367,.692),(.346,-.432,.616),(.208,-.46,.692)],[(0,1,2,3,4)])
pocket.data.materials[0]=blue
for name,z,length,mat in [('Pencil',.961,.133,pure),('Pencil cap',1.095,.04,red)]:
    shaft=band(name,(.38+(z-.96)*.23,-.405,z),(.033,.033,length),mat)
    shaft.parent=root;shaft.rotation_euler[1]=.225
lumbar=b.data.objects.new("Lumbar",None)
sc.collection.objects.link(lumbar)
lumbar.location=waist.location+Vector((0,0,.225))
# Bake the existing shirt silhouette once. Its lower half is an empty deformable shell.
import bmesh
b.context.view_layer.update()
fabric=b.data.meshes.new_from_object(sweater.evaluated_get(b.context.evaluated_depsgraph_get()))
sweater.modifiers.clear()
sweater.data=fabric
bm=bmesh.new()
bm.from_mesh(fabric)
for i in range(1,10):
    bmesh.ops.bisect_plane(bm,geom=list(bm.verts)+list(bm.edges)+list(bm.faces),
        plane_co=(0,0,.055+i*.06),plane_no=(0,0,1),dist=.00001)
bm.to_mesh(fabric)
bm.free()
fabric.update()
def weights(z):
    u=max(0,min(1,(z-.19)/.55))
    v=1-u
    return dict(pelvis=v**3,lumbar=3*u*v*v,thoracic=3*u*u*v,body=u**3)
thoracic=b.data.objects.new("Thoracic spine",None)
sc.collection.objects.link(thoracic)
thoracic.location=waist.location+Vector((0,0,.445))

scaps={}
for s in [-1,1]:
    obj=b.data.objects.new("Scapula",None)
    sc.collection.objects.link(obj)
    obj.parent=root
    obj.location=(s*.245,0,1.29)
    upper=rig[s][0]
    upper.parent=obj
    upper.location=(s*.473,0,0)
    # Sloped yoke over the clavicle, leaving the axilla open.
    cap=volume('Shoulder seam',(s*.23,0,.137),(.36,.202,.165),blue)
    cap.parent=obj
    for v in cap.data.vertices:
        u=s*v.co.x
        v.co.z=v.co.z*(1-.16*u)-.49*u
        v.co.y*=1-.13*u
    cap.data.update()
    scaps[s]=obj
P={'pelvis':None,'lumbar':'pelvis','thoracic':'lumbar','body':'thoracic','neck':'body','earL':'neck','earR':'neck','scapL':'body','scapR':'body'}
nodes={'pelvis':waist,'lumbar':lumbar,'thoracic':thoracic,'body':root,'neck':neck,'earL':left,'earR':right,'scapL':scaps[-1],'scapR':scaps[1]}
for s,side in [(-1,'L'),(1,'R')]:
    for key,par,o in zip(['arm','fore','palm','thigh','shin','shoe'],['scap','arm','fore','pelvis','thigh','shin'],rig[s]):
        P[key+side]=par if par in ('body','pelvis') else par+side
        nodes[key+side]=o
for side in 'LR':
    shoe=nodes['shoe'+side]
    toe=b.data.objects.new('Arch '+side,None)
    sc.collection.objects.link(toe)
    toe.parent=shoe
    toe.location=(0,-.118,.186)
    nodes['toe'+side]=toe
    P['toe'+side]='shoe'+side
def toe_weight(y):
    u=max(0,min(1,(-y-.002)/.062))
    return u*u*(3-2*u)
# Femoral neck and shaft are two parts of one rigid femur.
for side,sign in [('L',-1),('R',1)]:
    P['shaft'+side]='thigh'+side
    P['shin'+side]='shaft'+side
def femur_frame(res):
    for side,sign in [('L',-1),('R',1)]:
        res['shaft'+side]=res['thigh'+side]@Matrix.Translation((sign*.092,.018,-.111))
    return res
def matrices():
    b.context.view_layer.update()
    res={}
    for k,o in nodes.items():
        loc,q,scale=o.matrix_world.decompose()
        if k.startswith('shoe'):loc+=q@Vector((0,.01,.334))
        if k=='body':loc+=q@Vector((0,0,.72))
        res[k]=Matrix.LocRotScale(loc,q,None)
    return femur_frame(res)
def capture():
    M=matrices()
    return {k:list(m.translation)+list(m.to_quaternion()) for k,m in M.items()}
sc.frame_set(1)
rest=matrices()
def owner(ob):
    while ob:
        for key,o in nodes.items():
            if ob==o:return key
        ob=ob.parent
    return None
items=[(o,owner(o)) for o in list(sc.objects) if o.type in ['MESH','CURVE'] and owner(o)]
# Rounded triangular ribcage, broad costal margin and a soft anterior ridge.
def reshape_ribs(p):
    z=p.z+.72
    rise=max(0,min(1,(z-.19)/.62))
    taper=max(0,min(1,(1.39-z)/.58))
    rim=rise*rise*(3-2*rise)*taper
    inset=max(0,1-abs(z-1.22)/.28)
    front=max(-1,min(1,-p.y/.45))
    # Keep the anterior ridge, but scoop in the sides below the armhole.
    underarm=m.exp(-((z-1.035)/.235)**2)
    p.x=(p.x+.038*min(1,z/.6))*(1-.134*rim-.165*underarm-.035*inset-.04*rim*front)
    p.y*=1+rim*(.108+.106*max(0,front)*(1-min(1,abs(p.x)/.62)))
    return p
for ob,k in items:
    if k!='body' or ob.type!='MESH' or ob.name.startswith(('Collar','Neck','Pearl')):continue
    M=rest[k].inverted()@ob.matrix_world
    if ob!=sweater:ob.data=ob.data.copy()
    inv=M.inverted()
    for v in ob.data.vertices:v.co=inv@reshape_ribs(M@v.co)
    ob.data.update()
# Arch clearance under the midfoot, shared by both renderers.
for ob,k in items:
    if k.startswith("arm") and ob.type=="MESH":
        M=rest[k].inverted()@ob.matrix_world
        ob.data=ob.data.copy()
        for v in ob.data.vertices:
            p=M@v.co
            if p.z>0:
                p.z*=.68
                v.co=M.inverted()@p
    if k.startswith("thigh") and ob.type=="MESH":
        M=rest[k].inverted()@ob.matrix_world
        offset=(rest[k].inverted()@rest['shaft'+k[-1]]).translation
        ob.data=ob.data.copy()
        for v in ob.data.vertices:
            p=M@v.co
            # Section centres follow the trochanter-knee line in the rotating femur frame.
            w=min(1,max(0,(p.z+.884)/(.884+offset.z)))
            if ob.name.startswith('Culotte'):
                # The top of each trouser leg sits under the pelvic shell.
                tuck=min(1,max(0,(p.z+.34)/.38))
                p.x*=1-.34*tuck
                p.y*=1-.21*tuck
                p.z-=.145*tuck
                w*=1-.72*tuck
            p.x+=offset.x*w
            p.y+=offset.y*w
            v.co=M.inverted()@p
    if k.startswith("shoe") and ob.type=="MESH":
        ob.data=ob.data.copy()
        M=rest[k].inverted()@ob.matrix_world
        for v in ob.data.vertices:
            p=M@v.co
            y=p.y*.25
            arch=.017*m.exp(-((y+.032)/.031)**2)
            roll=max(0,-.106-y)*.36+max(0,y-.049)*.30
            p.z+=4*(arch+roll)*max(0,min(1,(-p.z-.048)/.24))
            v.co=M.inverted()@p
# Export evaluated visual geometry with distinct materials. All coordinates in metres.
fabric.calc_loop_triangles()
M=rest['pelvis'].inverted()@sweater.matrix_world
points=[M@v.co for v in fabric.vertices]
skin=dict(vertex=[x*.25 for pt in points for x in pt],face=[i for t in fabric.loop_triangles for i in t.vertices],bones={})
for key in weights(0):
    bind=rest['pelvis'].inverted()@rest[key]
    pairs=[(i,weights(pt.z)[key]) for i,pt in enumerate(points) if weights(pt.z)[key]>1e-7]
    skin['bones'][key]=[list(bind.translation*.25),list(bind.to_quaternion()),[i for i,w in pairs],[w for i,w in pairs]]
json.dump(skin,open(out/'shirt.json','w'))
deps=b.context.evaluated_depsgraph_get()
groups=defaultdict(lambda:[[],[]])
for ob,k in items:
    if ob==sweater:continue
    ev=ob.evaluated_get(deps)
    mesh=ev.to_mesh()
    mesh.calc_loop_triangles()
    T=rest[k].inverted()@ev.matrix_world
    seen={}
    for tri in mesh.loop_triangles:
        idx=[blue,white,red,pure,ice,navy,cloth].index(mesh.materials[tri.material_index].original)
        group='specs' if ob.parent==O['05 • Spectacles'] else k
        vs,fs=groups[group,idx]
        ids=[]
        for i in tri.vertices:
            if (i,idx) not in seen:
                vs.append(T@mesh.vertices[i].co*.25)
                seen[i,idx]=len(vs)
            ids.append(seen[i,idx])
        fs.append(ids)
    ev.to_mesh_clear()
for (k,idx),(vs,fs) in groups.items():
    with open(out/'meshes'/f'{k}_{idx}.obj','w') as file:
        file.writelines('v %.7f %.7f %.7f\n'%tuple(v) for v in vs)
        file.writelines('f %d %d %d\n'%tuple(f) for f in fs)
