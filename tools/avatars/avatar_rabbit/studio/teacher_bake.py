from labels import take_label
exec(open('teacher.py',encoding='utf8').read().split('# Export evaluated')[0])
from mathutils import Quaternion
P['specs']='neck';rest['specs']=rest['neck'].copy()
P['index']='palmL';rest['index']=rest['palmL']@Matrix.Translation((0,0,-.09))
items=[(o,'specs' if o.parent==O['05 • Spectacles'] else k) for o,k in items]
finger=volume('Index finger',(0,0,0),(.072,.072,.144),white)
finger.parent=None
finger.matrix_world=rest['index']@Matrix.Diagonal((.072,.072,.144,1))
b.context.view_layer.update()
items.append((finger,'index'))
# Freeze rigid visuals relative to joint spaces; replace procedural controls with real bones.
for side in 'LR':
    key='thumb'+side
    P[key]='palm'+side
    # Reuse the original thumb mesh. No second sphere at the base.
    ob=O['Thumb '+side]
    rest[key]=rest[P[key]]@Matrix.Translation(Vector((-.148 if side=='R' else .148,-.092,-.04))*.852)
    items=[(obj,key if obj==ob else parent) for obj,parent in items]
b.context.view_layer.update()
mats={o:o.matrix_world.copy() for o,k in items}
for ob,k in items:
    ob.animation_data_clear()
    if ob.type=='MESH' and ob.data.shape_keys:ob.data.shape_keys.animation_data_clear()
    ob.parent=None
    ob.matrix_world=mats[ob]
for ob in list(sc.objects):
    if ob.type=='EMPTY':b.data.objects.remove(ob,do_unlink=True)
b.ops.object.select_all(action='DESELECT')
arm=b.data.armatures.new('avatar_rabbit • 29 links')
actor=b.data.objects.new('avatar_rabbit • Rabbit',arm);sc.collection.objects.link(actor)
actor['character']='avatar_rabbit';actor['gender']='female'
actor['scale_note']='1 Blender unit = 0.25 m in MuJoCo'
actor['motion']='Baked MuJoCo results • 24 fps'
arm.display_type='OCTAHEDRAL'
b.context.view_layer.objects.active=actor
actor.select_set(True)
b.ops.object.mode_set(mode='EDIT')
def depth(k):return 0 if not P[k] else 1+depth(P[k])
P=dict(sorted(P.items(),key=lambda pair:depth(pair[0])))
for k,parent in P.items():
    bone=arm.edit_bones.new(k)
    bone.head=rest[k].translation
    direct=Vector((0,0,.45))
    if k=='body':direct=Vector((0,0,1.55))
    elif k=='lumbar':direct=Vector((0,0,.22))
    elif k=='thoracic':direct=Vector((0,0,.275))
    elif k.startswith('scap'):direct=rest['arm'+k[-1]].translation-bone.head
    elif k=='specs':direct=Vector((0,-.72,.56))
    elif k=='index':direct=Vector((0,0,-.14))
    elif k=='neck':direct=Vector((0,0,1.17))
    elif k.startswith('ear'):direct=Vector((-.06 if k=='earL' else .9,0,1.08 if k=='earL' else .42))
    elif k.startswith("thigh"):direct=rest["shaft"+k[-1]].translation-bone.head
    elif k.startswith("shin"):direct=Vector((0,0,-.996))
    elif k.startswith("shaft"):direct=Vector((0,0,-.884))-(rest['thigh'+k[-1]].inverted()@rest[k]).translation
    elif k.startswith('shoe'):direct=Vector((0,-.128,-.148))
    elif k.startswith('toe'):direct=Vector((0,-.28,-.14))
    elif k!='pelvis':direct=rest[k].to_quaternion()@Vector((0,0,-.22 if k.startswith('palm') else -.78))
    else:direct=Vector((0,0,.225))
    bone.tail=bone.head+direct
    if parent:bone.parent=arm.edit_bones[parent]
b.ops.object.mode_set(mode='OBJECT')
b.context.view_layer.update()
for ob,k in items:
    if k.startswith("shoe") and ob.type=="MESH":
        M=rest[k].inverted()@mats[ob]
        heel=ob.vertex_groups.new(name=k)
        toes=ob.vertex_groups.new(name='toe'+k[-1])
        for v in ob.data.vertices:
            w=toe_weight((M@v.co).y*.25)
            heel.add([v.index],1-w,'REPLACE')
            toes.add([v.index],w,'REPLACE')
        ob.parent=actor
        ob.modifiers.new('Arch','ARMATURE').object=actor
    elif ob==sweater:
        M=rest['pelvis'].inverted()@mats[ob]
        for key in weights(0):
            group=ob.vertex_groups.new(name=key)
            for vertex in ob.data.vertices:
                w=weights((M@vertex.co).z)[key]
                if w>1e-7:group.add([vertex.index],w,'REPLACE')
        ob.parent=actor
        ob.modifiers.new('Flexible shirt','ARMATURE').object=actor
    else:
        ob.parent=actor;ob.parent_type='BONE';ob.parent_bone=('shaft'+k[-1]) if k.startswith('thigh') else k
b.context.view_layer.update()
for ob,k in items:ob.matrix_world=mats[ob]
actor.animation_data_create()
B={k:arm.bones[k].matrix_local.copy() for k in P}
sc.timeline_markers.clear()
selection=json.load(open(out/'selection.json'))
names = {
    'A02':'Twist', 'A02B':'Twist - left hand on hip', 'A03':'Monkey', 'A05':'Box step',
    'A06':'Pony', 'A07':'Go-Go', 'A09':'Hands on hips', 'A11':'Forward bow',
    'A12':'Signature pose', 'A13':'Single Fresno', 'A14':'Travelling wave', 'A15':'Invisible Wall',
}
for code in selection['active']:
    name=names[code]
    label=take_label(code)
    clip=json.load(open(out/(label+'-baked.json')))
    act=b.data.actions.new(code+' • '+name)
    act.use_fake_user=True
    actor.animation_data.action=act
    prev={}
    for frame,sample in enumerate(clip,1):
        T={}
        for k,par in P.items():
            if k not in sample:
                world=T[par]@B[par].inverted()@rest[k]
            else:
                v=sample[k];world=Matrix.LocRotScale(Vector(v[:3]),Quaternion(v[3:7]),None)
            T[k]=world@rest[k].inverted()@B[k]
            local=B[k].inverted()@T[k] if not par else B[k].inverted()@B[par]@T[par].inverted()@T[k]
            pb=actor.pose.bones[k]
            q=local.to_quaternion()
            if k in prev and prev[k].dot(q)<0:q.negate()
            prev[k]=q.copy()
            pb.rotation_quaternion=q
            pb.location=local.translation
            if k.startswith('thumb'):
                # Bone Y follows the digit's long axis (glove Z).
                amount=sample.get(k,[0]*8)[7] if k in sample else 0
                scale=Vector((.11/(.115*.852),.11/(.128*.852),.196/(.157*.852)))
                basis=(rest[k].inverted()@B[k]).to_3x3()
                pb.scale=Vector((1,1,1)).lerp((basis.inverted()@Matrix.Diagonal(scale)@basis).to_scale(),amount)
                pb.keyframe_insert('scale',frame=frame,group=k)
            pb.keyframe_insert('rotation_quaternion',frame=frame,group=k)
            pb.keyframe_insert('location',frame=frame,group=k)
    act.use_frame_range=True;act.frame_start=1;act.frame_end=len(clip)
    if code=='A12':primary=act
actor.animation_data.action=primary
sc.render.fps=24;sc.render.fps_base=1.0
sc.frame_start=1;sc.frame_end=48
sc.frame_set(48)
sc.render.filepath='//avatar_rabbit-'
sc.camera.data.ortho_scale=7.45
sc.camera.location=(0,-10,4.12)
sc.camera.rotation_euler=(Vector((0,0,3.12))-sc.camera.location).to_track_quat('-Z','Y').to_euler()
b.context.preferences.filepaths.save_version=0
b.ops.wm.save_as_mainfile(filepath=os.path.abspath('avatar_rabbit-Final/avatar_rabbit-Teacher.blend'))
