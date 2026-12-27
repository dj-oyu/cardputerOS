"""Hand-local contact study. Units: one art unit = one mm in the solver."""
import numpy as np
import mujoco as mj
from hand_study import fingers


def vec(p):
    return ' '.join(str(x*.001) for x in p)


def solve(count):
    if not 0 <= count <= 4:
        raise ValueError('hook count must be 0..4')
    hand=fingers(.65,[0]*4)
    # Slide across the rounded end of the iliac crest, so unused fingers
    # curl beside it. All four digits still collide with the same surface.
    edge=42-14*count
    xml=['''<mujoco><compiler angle="radian"/>
      <option timestep=".001" gravity="0 8.5 4.9" integrator="implicitfast"/>
      <default><geom friction=".55 .01 .001" solref=".005 1" solimp=".98 .999 .001"/></default>
      <worldbody>''',
      f'<geom name="crest" type="capsule" fromto="{vec([edge,23,51])} .09 .023 .051" size=".013" contype="1" conaffinity="2"/>',
      '''<body name="wrist">
        <joint type="slide" axis="0 1 0" stiffness="220" damping="5"/>
        <joint type="slide" axis="0 0 1" stiffness="190" damping="4"/>
        <inertial pos="0 0 .02" mass=".04" diaginertia=".00002 .00002 .00002"/>''']
    for i,chain in enumerate(hand[:4]):
        targets=(.27,1.12,.63) if i<count else (.6,.92,.56)
        for j,(a,b) in enumerate(zip(chain[1:],chain[2:])):
            offset=a if j==0 else a-chain[j]
            link=b-a
            xml.append(f'''<body pos="{vec(offset)}">
            <joint axis="-1 0 0" stiffness="{(.045,.026,.014)[j]}" springref="{targets[j]}"
              armature=".000002" damping=".0006" range="-.42 1.9"/>
            <geom name="d{i}_{j}" type="capsule" fromto="0 0 0 {vec(link)}" size="{(.008,.0075,.007)[j]}"
              mass=".003" contype="2" conaffinity="1"/>
            <site name="tip{i}_{j}" pos="{vec(link)}" size=".001"/>''')
        xml.append('</body>'*3)
    xml.append('</body></worldbody></mujoco>')
    m=mj.MjModel.from_xml_string(''.join(xml))
    d=mj.MjData(m)
    force=np.zeros(4)
    for t in range(800):
        mj.mj_step(m,d)
        if t<700:continue
        for j,c in enumerate(d.contact):
            digit=m.geom(max(c.geom)).name
            wrench=np.empty(6)
            mj.mj_contactForce(m,d,j,wrench)
            force[int(digit[1])]+=wrench[0]/100
    origin=d.body('wrist').xpos
    for i in range(4):
        for j in range(3):
            hand[i][j+2]=(d.site(f'tip{i}_{j}').xpos-origin)*1000
    return hand,force,d.qpos[:2]*1000,d.qvel.copy()


if __name__=='__main__':
    for count in range(5):
        hand,force,shift,vel=solve(count)
        print(count,force.round(3),shift.round(2),abs(vel).max().round(5))
        assert np.array_equal(force>.01,np.arange(4)<count)
