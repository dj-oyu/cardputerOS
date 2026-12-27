# avatar_rabbit motion study

For the complete production workflow, see [avatar_rabbit.md](../../../examples/zclaw/avatar/characters/avatar_rabbit.md).
Run `uv run --managed-python --python 3.11.7 --locked --script tools/avatars/avatar_rabbit/rebuild.py`
from the repository root. The following sections describe individual studies.

ShapoGFX motion study, separate from the avatar_rabbit.js firmware portrait.
Run from the repository root with Bash, g++, Python 3 and ffmpeg.

    bash tools/avatars/avatar_rabbit/render.sh
    ffmpeg -framerate 24 -f image2pipe -vcodec ppm -i build/avatar_rabbit/A12-B.ppm -pix_fmt yuv420p A12.mp4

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

    bash tools/avatars/avatar_rabbit/render.sh A09
    bash tools/avatars/avatar_rabbit/render.sh A09 angle
    bash tools/avatars/avatar_rabbit/render.sh A09 lead
    bash tools/avatars/avatar_rabbit/render.sh B
    cat build/avatar_rabbit/A09-lead-C.ppm build/avatar_rabbit/A12-B.ppm | ffmpeg -framerate 24 -f image2pipe -vcodec ppm -i - -pix_fmt yuv420p A09-A12.mp4

The first two commands produce A09-C.ppm and A09-angle-C.ppm. The lead
variation looks toward the turn over its final five frames to enter A12 B.

## Upper-body dance studies

Run from the repository root on Linux. Use `bash tools/avatars/avatar_rabbit/render.sh dance`
to render all seven studies, or select takes by ID. Add `--sample` for eight
frames per view in separate files ending in `-sample.ppm`.

```sh
bash tools/avatars/avatar_rabbit/render.sh dance A03 A11
ffmpeg -framerate 24 -i build/avatar_rabbit/A03.ppm -framerate 24 -i build/avatar_rabbit/A03-side.ppm -filter_complex hstack -pix_fmt yuv420p A03.mp4
```

A02, A02B, A03, A05, A06, A07 and A11 share the host rig and use
continuous camera gaze for comparison. Each view has 96 frames. The takes
directory contains joint channels only. To refresh from the original MuJoCo
bakes, run `python3 tools/avatars/avatar_rabbit/extract.py /path/to/baked-directory`.
These previews do not enable any dance in firmware.

## Editable accessory playback

Full dance renders also emit B3R1 files, one per view. The 8-byte header
contains the magic, bone count, frame count, fps and view. Signed parent
bytes precede the little-endian int16 triples (x and y times 16, radians
times 4096). A 96-frame clip is 12,702 bytes. No raster data is stored.

Load a clip once using createAvatarRabbitRig from outfit.js and a Uint8Array.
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
on the SD, copy build/avatar_rabbit/A11-side.rig as /sd/a11.rig, and run
`jsapp /sd/preview.js`. The Canvas runs at 30 fps and samples the
24 Hz clip using elapsed time. The blue backdrop isolates the four parts.

## Baking during SD image assembly

Append `--avatar_rabbit-study A11 --avatar_rabbit-side` to the normal examples/zclaw/image.py
command. Omit --avatar_rabbit-side for the front projection. Only the selected study
is packaged, independently of the current avatar_rabbit chat portrait. To produce
the three files without building an image, run

    python3 -B tools/avatars/avatar_rabbit/bake.py A11 build/avatar_rabbit/device --side

Copy that output to /sd/zclaw/avatar_rabbit and run `jsapp /sd/zclaw/avatar_rabbit/preview.js`.
The standalone preview isolates the upper arms, cuffs and torso details.
Keep the generated player with its matching projection.

Edit parts individually in make_parts.py and constraints in dual.py and
reel.py. The clip compiler folds static children into the local vector
paths of their parents. Sleeve vertices use a rest point, a length term
and a curvature term. Keep those shapes affine in length and depth.
The legacy player mode uses 18 poseRig rows. Each frame contains 108 bytes of keys,
6 bytes of pocket correction and two bytes of sleeve depth. A 26-byte
header includes the parent table. Clips with a sliding buckle (A07)
use B3R3 with one extra signed byte per frame in half-pixel units
relative to the initial buckle. Other clips remain B3R2. The full host
drawing projects the placket and button centers using world yaw at the
rib cage, lumbar joint and pelvis. Test with
`python3 -B tools/avatars/avatar_rabbit/test_bake.py`.

### Head attachments (B3R5, default CLI export)

    python3 -B tools/avatars/avatar_rabbit/bake.py A11 build/avatar_rabbit/parts
    bash tools/avatars/avatar_rabbit/render.sh dance A11 --d2 --contacts --head-parts
    bash tools/avatars/avatar_rabbit/render.sh B --contacts --head-parts

The editable sources retain all controls. In the 12-row playback rig the
glasses and ears are rigid attachments on head row 8. The 21-byte header
contains 12 parent indices and a buckle flag after the common eight bytes.
Each frame is 32 signed shorts, a little-endian attachment word, and the
same eight bytes for clothes plus an optional sliding-buckle byte. The word
holds signed glasses Y (low 10 bits, 1/16 unit), left ear and right ear
(11 bits each, 1/4096 radian). Out-of-range motion fails at bake time.
A normal 96-frame clip occupies 7,317 bytes. The 12-row buffer is 576 bytes.

After pose(), headParts() returns a reused object with the projected
glasses origin and both ear direction vectors. Rotate each ear about its
own illustrated hinge. The on-device outfit study draws no face and skips
this calculation. The full host review (--head-parts) uses Node, the same
JS decoder, and the native dual executable. It projects these attachments
before drawing the full illustration. The 22-row host editing file stays
separate. Use --legacy with bake.py for 18 bones.

### Experimental 15-bone export

    python3 -B tools/avatars/avatar_rabbit/bake.py A11 build/avatar_rabbit/compact-a11 --compact

B3R4 keeps the editable hierarchy intact. It drops the identity root and
adds each quantized clavicle translation to its shoulder and collar leaf.
The remaining 15 joints retain their order. The 24-byte header contains the
usual eight bytes, 15 parent indices and a sliding-buckle flag. Each frame
has 35 signed shorts in joint order (four XY pairs, five XYZ triples,
glasses Y, three XYZ triples and two ear angles), the same eight bytes of
pocket and cuff data, and the optional signed slide byte. Z denotes angle.
Fixed zero fields and nonrotating parents are checked at export. Use the
generated player with this clip. B3R2 and B3R3 remain readable.

For 96 frames the file shrinks from 11,162 to 7,512 bytes (11,258 to
7,608 with slide). The JS pose buffer drops from 864 to 720 bytes.
The native bridge still allocates a fixed 24-bone arena. The preview
only draws the outfit study. These are not whole-avatar RAM or FPS figures.
Run test_bake.py with Node available to compare both players' input keys
and outfit commands. The JS test supplies matching transforms as a fixture,
so native pose interpolation needs a separate bridge check.

## A03 arm dynamics comparison

A03 keeps the timed motion. Select A03-physics explicitly in render.sh
dance or bake.py to use the alternate 96-frame take. Both share the camera and
arm artwork. The physical version adds up to 42 degrees of target elbow
flexion as the wrist rises and opens the projected elbow plane for clarity. The physics take skips the
manual swing retiming. Its JSON is sufficient for rendering and packing.

To regenerate the take from the original Blender export, use Python with
NumPy and MuJoCo 4.2.0. Pass the avatar_rabbit-Final directory containing avatar_rabbit.xml,
meshes/, targets.json and level3.json (generated in build/avatar_rabbit-repro-*/studio/avatar_rabbit-Final by rebuild.py).

    python simulate_arms.py /path/to/avatar_rabbit-Final takes/A03-physics.json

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

From the repository root, with the same avatar_rabbit-Final data used above:

    python tools/avatars/avatar_rabbit/hand_study.py /path/to/avatar_rabbit-Final build/avatar_rabbit/anatomy
    bash tools/avatars/avatar_rabbit/render.sh dance A03-physics --depth --hands

The first command checks the 96-frame take and projects the hand surfaces
using MuJoCo palm orientations. The second draws the paths at the wrist pins
in A03-hands.ppm and A03-hands-side.ppm. Omit --hands for the prior fist.
Regenerate after changing the simulated motion or camera. Finger joints
are kinematic with fixed grip. The rounded volumes overlap at soft tissue.
This preview does not add finger tracks to the device clip.

### Fist silhouette sweep

After hand_study.py, run these from the repository root:

    python tools/avatars/avatar_rabbit/round_study.py build/avatar_rabbit/anatomy
    python tools/avatars/avatar_rabbit/round_study.py build/avatar_rabbit/anatomy A2
    bash tools/avatars/avatar_rabbit/render.sh dance A03-physics --depth --hands --round=A2

The sweep measures 427 surface settings over 24 frames, two hands and
two views. metrics.csv reports the 95th percentile of absolute turning
angles on a 64-sample contour, area relative to the original, and RMS
coordinate displacement within the current padding level. It excludes
ink width, the forearm and internal strokes. The ten styles also vary
crease length. The second command exports all 96 frames for one style.
Omit --round=A2 to keep the original outline and stroke renderer.

D1..D4 keep B2's knuckles and use A1 filtering near the thumb with
increasing soft-tissue compression. D5 and D6 transfer the visible A1
creases to the D3 and D4 outlines. Export with the same commands,
substituting D5 for A2. All variants reuse the original palm rotations.

### D2 across the motion library (host)

    python tools/avatars/avatar_rabbit/round_study.py build/avatar_rabbit/anatomy --dance /path/to/avatar_rabbit-Final
    bash tools/avatars/avatar_rabbit/render.sh dance --d2

First run hand_study.py as above. The dance export reads the original
*-baked.json link positions for A02, A02B, A05, A06 and A07, checking
their wrist positions against the extracted takes. A03 uses the simulated
relaxed take. Other fists use a damped roll and bend model based on arm
extension and elevation. A05 compensates for the projected height constraint. Only the closed hand of A02B uses D2. A11, A09 and A12
retain their contact poses. The A03 output stem is A03-hands-D2. Other
affected stems use the take ID followed by -D2. The existing device clip
format does not store the per-view finger paths.


### Contact hand study

    python tools/avatars/avatar_rabbit/hip_contact.py
    python tools/avatars/avatar_rabbit/contacts.py build/avatar_rabbit/anatomy --hooks 2
    bash tools/avatars/avatar_rabbit/render.sh dance A02B A11 --d2 --contacts
    bash tools/avatars/avatar_rabbit/render.sh A09 --contacts
    bash tools/avatars/avatar_rabbit/render.sh A09 angle --contacts
    bash tools/avatars/avatar_rabbit/render.sh B --contacts

Run after the D2 export. Set --hooks to 0..4, counted from the index
finger. This is a hand-local MuJoCo solve against a rounded crest proxy,
using two wrist translations and three hinges per finger. The four fingers
all collide with the crest. The thumb is posed separately. The mean normal
force over the final 100 ms of an 800 ms solve must exceed 0.01 N for
each selected finger only. Units, loads and the crest are stylized.
The resulting pose is attached to the moving pelvis. A12 interpolates
the link directions toward a pinch. The thumb closes against the index
across the near temple from frames 18 to 23 (zero-based), before the lift.
The wrist tracks the pad midpoint on the animated temple segment.
This is geometric IK, with no force solve against the glasses. Contact hands use longer depth boundaries
than the closed D2 fists to show finger flexion. No per-frame hand dynamics run on the device.

For A12 use `bash tools/avatars/avatar_rabbit/render.sh B --contacts --wrist -18`.
This angle in degrees is added during the lift, about the pad contact
on the temple. Zero follows the head tilt. The selected A12 pinch pose (X3, Y2, Z1)
uses local offsets X 0°, Y −20°, Z −40°. They ramp in from frames 10 to 20.
Use `contacts.py` options `--pinch-x`
and `--pinch-y` in degrees to vary either local axis with this twist fixed.
Both waist hands share a
fixed relief model (joint depth scaled to 0.5 in frontal space, with
unchanged pad radii). Mirror once and orbit both by the torso camera yaw
of 1.04 radians. No view-dependent scaling or per-side yaw is applied.
The relief is an illustration adjustment after the MuJoCo contact solve.

### Live avatar_rabbit portrait

Run `python -B tools/avatars/avatar_rabbit/portrait.py` from the repository root after
editing the motion sources. The checked-in `avatar/layers/avatar_rabbit.rig` contains
nine length-prefixed B3R5 tracks in A12, A09, A03-physics, A11, A02,
A02B, A05, A06, A07 order.
Both image.py and avatar/demo.py install it as /sd/layers/avatar_rabbit.rig.
The avatar_rabbit character lazily loads the tracks and calls Canvas.poseRig every
frame. The accompanying avatar_rabbit.parts stores premultiplied BGRA attachments.
Regenerate from build/avatar_rabbit after the contacts and D2 studies with
`python -B ../../tools/avatars/avatar_rabbit/portrait_parts.py` (Pillow), then run
portrait.py again to incorporate the matching wrist anchors.
The pack holds two ears, ten pairs of head and spectacle contours with
gaze points, 28 hand shapes, a shirt, three collar pieces, three facial details and one shared upper arm.
Nine additional pairs of A12 collar folds follow the two clavicle pins.
The remaining parts are 24 representative D2 fists and a rounded mouth.
The last 960 bytes select the hand shapes for the five additional dances
per frame and side. Bit 7 puts the arm behind the chest.
The shirt spans the ribs, lumbar and hip joints on a 2 by 8 mesh.
During A12 the centre column turns farther than the seam. Draw the far arm
before the chest, the near shoulder before both collar folds, and the
exposed elbow, forearm and fingers in front of the face. Preserve this
order through both the approach and the return.
portrait_parts.py composites the pen, pocket, belt and buckle into this
texture in the rest pose. The upper arm includes the sleeve and piping.
Its 5 by 1 mesh pins the first and last internal columns to the shoulder
and elbow. The two 42-unit caps retain their shape while the middle stretches.
Regenerate the SD with the matching JS and avatar_rabbit.parts together.
The head and hand samples switch at discrete angles. A12 reverses after
the lift to return to rest. The live expression controls the eyes and mouth.
