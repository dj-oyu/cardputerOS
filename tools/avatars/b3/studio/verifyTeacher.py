import bpy as b,os,json
from mathutils import Vector
os.chdir('B3-Final')
b.ops.wm.open_mainfile(filepath=os.path.abspath('B3-Teacher.blend'))
a=next(ob for ob in b.context.scene.objects if ob.type=='ARMATURE')
active=json.load(open('selection.json'))['active']
assert sorted(act.name.split()[0] for act in b.data.actions if act.name.startswith('A0') or act.name.startswith('A1'))==sorted(active)
err=0
for i in range(1,14):
    if ('A02B' if i==13 else 'A%02d'%i) not in active:continue
    act=next(ac for ac in b.data.actions if ac.name.startswith('A02B •' if i==13 else 'A%02d •'%i))
    a.animation_data.action=act
    clip=json.load(open((['walk','akimbo','strut','bow','finish','twistHip'][i-8] if i>=8 else 'level%d'%i)+'-baked.json'))
    for j in range(0,len(clip),8):
        b.context.scene.frame_set(j+1)
        err=max(err,max((a.pose.bones[k].head-Vector(v[:3])).length for k,v in clip[j].items()))
print(len(a.pose.bones),err)
if err > 1e-4:
    raise ValueError(f"Blender bone position error {err}")
