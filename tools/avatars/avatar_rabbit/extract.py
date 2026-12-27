"""Extract the joint channels used by the avatar_rabbit host rig from teacher_bake takes."""
from pathlib import Path
import json,sys
# A01 is archived alongside the other source takes. Exclude it from playback.
takes=dict(A02='level2',A02B='twistHip',A03='level3',
           A05='level5',A06='level6',A07='level7',A11='bow')
clips=(*takes,'A03-physics')
keys=('pelvis','lumbar','body','neck','earL','earR','armL','armR','foreL','foreR','palmL','palmR')
def extract(folder,selected=takes):
 out=Path(__file__).parent/'takes'
 out.mkdir(exist_ok=True)
 for name,take in selected.items():
  frames=json.loads((folder/(take+'-baked.json')).read_text())
  assert len(frames)==96
  lines=[json.dumps({k:[round(x,5) for x in f[k][:7 if k in keys[:6] or (name=="A14" and k.startswith("palm")) else 3]]
                     for k in keys},separators=(',',':')) for f in frames]
  (out/(name+'.json')).write_bytes(('[\n'+',\n'.join(lines)+'\n]\n').encode())
if __name__=='__main__':extract(Path(sys.argv[1]))
