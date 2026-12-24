#!/bin/sh
# Run after demo.py --record from the repository root.
set -eu
b=build/avatars
encode() {
    ffmpeg -loglevel error -y -f rawvideo -pix_fmt rgb565le -s 320x170 -r 20 -i "$@" \
        -vf scale=960:510:flags=neighbor -pix_fmt yuv420p -c:v libx264 -threads 3 \
        -crf 14 -movflags +faststart "$b/$name.mp4"
}
if test "${1:-}" = "--sky"; then
    name=sky
    encode "$b/sky.rgb"
    exit
fi
if test "${1:-}" = "--pilot"; then
    name=pilot
    encode "$b/pilot.rgb"
    exit
fi
if test "${1:-}" = "--portraits"; then
    name=portraits
    encode "$b/portraits.rgb"
    exit
fi
name=gallery
encode "$b/demo.rgb"
if test -f "$b/voice.rgb" && test -f build/voice/transcript.txt; then
    name=chat
    # Typed exchange lasts 70 frames, then 31 frames before the spoken reply.
    cat "$b/text.rgb" "$b/voice.rgb" | encode pipe:0 \
        -f s16le -ar 24000 -ac 1 -i build/voice/input.pcm \
        -f s16le -ar 24000 -ac 1 -i build/voice/reply.pcm \
        -filter_complex '[1:a]adelay=3600[a];[2:a]adelay=5050[b];[a][b]amix=inputs=2:normalize=0[o]' \
        -map 0:v -map '[o]' -c:a aac
fi
