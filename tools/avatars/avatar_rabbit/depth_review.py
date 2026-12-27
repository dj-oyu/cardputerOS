"""Replay A03 dynamics and compare visible surfaces in the same camera."""
import argparse
import json
from pathlib import Path
import subprocess
import mujoco as mj
import numpy as np
from simulate_arms import simulate


def review(folder, out, angles, still):
    out.mkdir(exist_ok=True, parents=True)
    states = []
    simulate(folder, out/'motion.json', lambda m,d: states.append(d.qpos.copy()))
    take = Path(__file__).parent/'takes/A03-physics.json'
    if json.loads(take.read_text()) != json.loads((out/'motion.json').read_text()):
        raise ValueError('Simulation differs from the illustrated take')
    m = mj.MjModel.from_xml_path(str(folder/'avatar_rabbit.xml'))
    d = mj.MjData(m)
    # Blender's L is screen left in front view (character's right).
    for i in range(m.ngeom):
        if m.geom_group[i] != 1:
            continue
        name = m.body(m.geom_bodyid[i]).name
        if name in ('scapL','armL','foreL','palmL'):
            m.geom_group[i] = 3
        elif name in ('scapR','armR','foreR','palmR'):
            m.geom_group[i] = 4
    opt = mj.MjvOption()
    cam = m.camera('front')
    cam.fovy[0] = 25
    width, height = 480, 480
    with mj.Renderer(m, height=height, width=width) as ren:
        def render(groups, depth=False):
            opt.geomgroup[:] = 0
            opt.geomgroup[groups] = 1
            opt.skingroup[:] = int(1 in groups)
            ren.update_scene(d, camera='front', scene_option=opt)
            if depth:
                ren.enable_depth_rendering()
            else:
                ren.disable_depth_rendering()
            return ren.render()

        for angle in angles:
            s,c = np.sin(np.radians(angle)),np.cos(np.radians(angle))
            cam.pos[:] = [-2.32*s,-2.32*c,1.01]
            mj.mju_mat2Quat(cam.quat,np.array([c,0.,-s,-s,0.,-c,0.,1.,0.]))
            args = ['ffmpeg','-v','error','-y','-f','rawvideo','-pix_fmt','rgb24',
                    '-s','960x480','-r','24','-i','-']
            if still:
                args += ['-frames:v','1',str(out/f'view{angle}.png')]
            else:
                args += ['-pix_fmt','yuv420p','-c:v','libx264','-crf','15',
                         '-movflags','+faststart',str(out/f'view{angle}.mp4')]
            with subprocess.Popen(args, stdin=subprocess.PIPE) as video:
                for q in (states[9:10] if still else states):
                    d.qpos[:] = q
                    mj.mj_forward(m,d)
                    full = render([1,3,4])
                    base = render([1,3])
                    arm = render([3],True)
                    torso = render([1],True)
                    overlap = (arm<4) & (torso<4)
                    for mask, color in [(arm<torso,[255,128,40]),(arm>=torso,[0,205,210])]:
                        sel = overlap & mask
                        base[sel] = .28*base[sel]+.72*np.array(color)
                    video.stdin.write(np.hstack((full,base)).tobytes())
            if video.returncode:
                raise RuntimeError('ffmpeg failed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('folder',type=Path)
    parser.add_argument('out',type=Path)
    parser.add_argument('--angles',type=float,nargs='+',default=[0,60])
    parser.add_argument('--still',action='store_true')
    review(**vars(parser.parse_args()))
