#!/bin/sh
# Re-renders the multicam screenshots in docs/screenshots from a generated
# shoot: one scene filmed three ways (wide, close in two clips, a portrait
# phone) plus a separate audio recording, switched live by a key script
# through the hidden self-test. Needs ffmpeg, ImageMagick and a built
# build/multicam. The trimmer's screenshot is of a real recording and is
# not made here. These two are placeholders: once shots of real footage
# replace them (docs/screenshots/README.md), don't run this again.
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
bin="$root/build/multicam"
[ -x "$bin" ] || { echo "screenshots: build first (no $bin)" >&2; exit 1; }
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir -p gig/rec gig/wide gig/close gig/phone

ffmpeg -v error -f lavfi \
    -i "mandelbrot=s=1920x1080:r=25:start_scale=2.2:end_scale=0.02:end_pts=1500" \
    -t 60 -c:v libx264 -crf 14 -preset veryfast -pix_fmt yuv420p scene.mp4
ffmpeg -v error -f lavfi \
    -i "anoisesrc=d=60:c=pink:a=0.5:seed=7,tremolo=f=0.7:d=0.8,lowpass=f=5000" \
    -ar 48000 gig/rec/room.wav
clip() { # clip OUT START LENGTH FILTER FPS
    ffmpeg -v error -ss "$2" -t "$3" -i scene.mp4 -ss "$2" -t "$3" \
        -i gig/rec/room.wav -map 0:v -map 1:a -vf "$4" -r "$5" -c:v libx264 \
        -crf 20 -preset veryfast -g 25 -pix_fmt yuv420p -c:a aac "$1"
}
clip gig/wide/A001.mp4 1 58 "scale=1280:720" 25
clip gig/close/B001.mp4 3 27 "crop=800:450:560:315,scale=1280:720,eq=saturation=1.3" 25
clip gig/close/B002.mp4 34 24 "crop=800:450:560:315,scale=1280:720,eq=saturation=1.3" 25
clip gig/phone/P001.mp4 8 37 "crop=608:1080:656:0,scale=720:1280,eq=brightness=0.05" 30

cd gig
"$bin" import gig.multicam.json rec/room.wav wide/* close/* phone/* >/dev/null
step="shift+right 150"
ten="$step $step $step $step $step $step $step $step $step $step"
# Ten seconds in, play and switch like an operator would, stop, save.
"$bin" gig.multicam.json --smoke ../multicam.ppm \
    "500 $ten space 2500 2 2500 3 2000 1 2500 2 2000 3 1500 1 1800 2 1200 space 400 ctrl+s 400"
"$bin" gig.multicam.json --smoke ../multicam-sync.ppm \
    "500 $ten $step $step $step $step $step $step $step $step f2 500"
cd ..
for shot in multicam multicam-sync; do
    magick "$shot.ppm" "$root/docs/screenshots/$shot.png"
    echo "docs/screenshots/$shot.png"
done
