# B3 motion study

ShapoGFX motion study, separate from the B3.js firmware portrait.
Run from the repository root with Bash, g++, Python 3 and ffmpeg.

    bash tools/avatars/b3/render.sh
    ffmpeg -framerate 24 -f image2pipe -vcodec ppm -i build/b3/A12-B.ppm -pix_fmt yuv420p A12.mp4

A12 uses the B gaze cue by default. The eyes meet the camera just before
the glasses lift. Pass A for a leading glance or C for continuous tracking.
The two-second clip uses the MuJoCo finish motion in joint12.json with one
weight shift from the akimbo motion in weight.json. The 22-bone rig runs through the production CardputerOS rig bridge
in dual.cpp and ink.cpp rasterizes its vector layers to RGB565.

## A09 and transition to A12

The A09 preview repeats a 24-frame weight shift twice. The source is the
akimbo take, beginning at frame 7, with the same hip phase as A12. The hands
are anchored to the pelvis. The arm and neck travel is adapted for the
illustration's proportions. Run these commands sequentially in the same
workspace because the renderer reuses its intermediate files.

    bash tools/avatars/b3/render.sh A09
    bash tools/avatars/b3/render.sh A09 angle
    bash tools/avatars/b3/render.sh A09 lead
    bash tools/avatars/b3/render.sh B
    cat build/b3/A09-lead-C.ppm build/b3/A12-B.ppm | ffmpeg -framerate 24 -f image2pipe -vcodec ppm -i - -pix_fmt yuv420p A09-A12.mp4

The first two commands produce A09-C.ppm and A09-angle-C.ppm. The lead
variation looks toward the turn over its final five frames to enter A12 B.

## Upper-body dance studies

Run from the repository root on Linux. Use `bash tools/avatars/b3/render.sh dance`
to render all seven studies, or select takes by ID. Add `--sample` for eight
frames per view in separate files ending in `-sample.ppm`.

```sh
bash tools/avatars/b3/render.sh dance A03 A11
ffmpeg -framerate 24 -i build/b3/A03.ppm -framerate 24 -i build/b3/A03-side.ppm -filter_complex hstack -pix_fmt yuv420p A03.mp4
```

A02, A02B, A03, A05, A06, A07 and A11 share the host rig and use
continuous camera gaze for comparison. Each view has 96 frames. The takes
directory contains joint channels only. To refresh from the original MuJoCo
bakes, run `python3 tools/avatars/b3/extract.py /path/to/baked-directory`.
These previews do not enable any dance in firmware.

## Editable accessory playback

Full dance renders also emit B3R1 files, one per view. The 8-byte header
contains the magic, bone count, frame count, fps and view. Signed parent
bytes precede the little-endian int16 triples (x and y times 16, radians
times 4096). A 96-frame clip is 12,702 bytes. No raster data is stored.

Load a clip once using createB3Rig from outfit.js and a Uint8Array.
Call pose(ctx, seconds) before drawing each frame. It returns the same
22-row Float32Array each time. Call draw(ctx, originX, originY, scale)
between the shirt and foreground arms to paint the four accessories.
The player clamps at the last frame. Looping is a caller decision.

Bones 18 and 19 attach the pocket and pen to rib 15. Bones 20 and 21
attach the belt and buckle to pelvis 13. The host solves the local keys
and the device interpolates two adjacent samples in Canvas poseRig.
The device module paints accessories only. The character study still uses
the host vector renderer for the other parts.

For a standalone accessory check put preview.js and outfit.js together
on the SD, copy build/b3/A11-side.rig as /sd/a11.rig, and run
`jsapp /sd/preview.js`. The Canvas runs at 30 fps and samples the
24 Hz clip using elapsed time. The blue backdrop isolates the four parts.

## Baking during SD image assembly

Append `--b3-study A11 --b3-side` to the normal examples/zclaw/image.py
command. Omit --b3-side for the front projection. Only the selected study
is packaged, independently of the current B3 chat portrait. To produce
the three files without building an image, run

    python3 -B tools/avatars/b3/bake.py A11 build/b3/device --side

Copy that output to /sd/zclaw/b3 and run `jsapp /sd/zclaw/b3/preview.js`.
The standalone preview isolates the upper arms, cuffs and torso details.
Keep the generated player with its matching projection.

Edit parts individually in make_parts.py and constraints in dual.py and
reel.py. The clip compiler folds static children into the local vector
paths of their parents. Sleeve vertices use a rest point, a length term
and a curvature term. Keep those shapes affine in length and depth.
The player uses 18 poseRig rows. Each frame contains 108 bytes of keys,
6 bytes of pocket correction and two bytes of sleeve depth. A 26-byte
header includes the parent table. Clips with a sliding buckle (A07)
use B3R3 with one extra signed byte per frame in half-pixel units
relative to the initial buckle. Other clips remain B3R2. The full host
drawing projects the placket and button centers using world yaw at the
rib cage, lumbar joint and pelvis. Test with
`python3 -B tools/avatars/b3/test_bake.py`.

## A03 arm dynamics comparison

A03 keeps the timed motion. Select A03-physics explicitly in render.sh
dance or bake.py to use the alternate 96-frame take. Both share the camera and
arm artwork. The physical version adds up to 42 degrees of target elbow
flexion as the wrist rises and opens the projected elbow plane for clarity. The physics take skips the
manual swing retiming. Its JSON is sufficient for rendering and packing.

To regenerate the take from the original Blender export, use Python with
NumPy and MuJoCo 4.2.0. Pass the B3-Final directory containing b3.xml,
meshes/, targets.json and level3.json (external authoring assets).

    python simulate_arms.py /path/to/B3-Final takes/A03-physics.json

The simulated character uses a supported pelvis and planted-foot loads.
The shoulder, elbow and wrist receive bounded tracking torques, with
gravity and link inertia integrated at 1920 Hz. The rigid links use
approximate cylinder inertias. Masses and gains are animation parameters.
One cycle is discarded before sampling at 24 Hz.

The default A03 simulation adds a pose-dependent rest angle to the
forearm roll and wrist flexion controllers. It uses the current link
directions at every simulation step. These are animation parameters,
not a muscle or tendon simulation. Pass --held to simulate_arms.py
to reproduce the earlier thumb-up take in a separate output file.

## A03 hand skeleton study (host preview)

From the repository root, with the same B3-Final data used above:

    python tools/avatars/b3/hand_study.py /path/to/B3-Final build/b3/anatomy
    bash tools/avatars/b3/render.sh dance A03-physics --depth --hands

The first command checks the 96-frame take and projects the hand surfaces
using MuJoCo palm orientations. The second draws the paths at the wrist pins
in A03-hands.ppm and A03-hands-side.ppm. Omit --hands for the prior fist.
Regenerate after changing the simulated motion or camera. Finger joints
are kinematic with fixed grip. The rounded volumes overlap at soft tissue.
This preview does not add finger tracks to the device clip.
