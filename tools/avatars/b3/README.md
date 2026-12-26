# B3 motion study

Host-only ShapoGFX preview, separate from the B3.js firmware portrait.
Run from the repository root with Bash, g++, Python 3 and ffmpeg.

    bash tools/avatars/b3/render.sh
    ffmpeg -framerate 24 -f image2pipe -vcodec ppm -i build/b3/A12-B.ppm -pix_fmt yuv420p A12.mp4

A12 uses the B gaze cue by default. The eyes meet the camera just before
the glasses lift. Pass A for a leading glance or C for continuous tracking.
The two-second clip uses the MuJoCo finish motion in joint12.json with one
weight shift from the akimbo motion in weight.json. The 18-bone rig runs
in dual.cpp and ink.cpp rasterizes its vector layers to RGB565.
