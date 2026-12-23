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
source="${1:-}"
t1="${2:-0}"
t2="${3:-0}"
t3="${4:-0}"
[ -z "$source" ] || source="$(realpath "$source")"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir -p gig/rec gig/wide gig/close gig/phone

# The scene: generated, or stretches of a real recording standing in for
# three cameras (SOURCE given). Each stretch is a different shot, and
# the first one's sound is laid under all of them, so they sync.
if [ -n "$source" ]; then
    part() { # part OUT START
        ffmpeg -v error -ss "$2" -t 60 -i "$source" -an -vf scale=1920:1080 \
            -r 25 -c:v libx264 -crf 14 -preset veryfast -pix_fmt yuv420p "$1"
    }
    part wide.mp4 "$t1"
    part close.mp4 "$t2"
    part phone.mp4 "$t3"
    ffmpeg -v error -ss "$t1" -t 60 -i "$source" -vn -ar 48000 gig/rec/room.wav
    wide_vf="scale=1280:720"
    close_vf="scale=1280:720"
    phone_vf="crop=608:1080:656:0,scale=720:1280"
else
    ffmpeg -v error -f lavfi \
        -i "mandelbrot=s=1920x1080:r=25:start_scale=2.2:end_scale=0.02:end_pts=1500" \
        -t 60 -c:v libx264 -crf 14 -preset veryfast -pix_fmt yuv420p wide.mp4
    cp wide.mp4 close.mp4
    cp wide.mp4 phone.mp4
    ffmpeg -v error -f lavfi \
        -i "anoisesrc=d=60:c=pink:a=0.5:seed=7,tremolo=f=0.7:d=0.8,lowpass=f=5000" \
        -ar 48000 gig/rec/room.wav
    wide_vf="scale=1280:720"
    close_vf="crop=800:450:560:315,scale=1280:720,eq=saturation=1.3"
    phone_vf="crop=608:1080:656:0,scale=720:1280,eq=brightness=0.05"
fi
clip() { # clip OUT SCENE START LENGTH FILTER FPS
    ffmpeg -v error -ss "$3" -t "$4" -i "$2" -ss "$3" -t "$4" \
        -i gig/rec/room.wav -map 0:v -map 1:a -vf "$5" -r "$6" -c:v libx264 \
        -crf 20 -preset veryfast -g 25 -pix_fmt yuv420p -c:a aac "$1"
}
clip gig/wide/A001.mp4 wide.mp4 1 58 "$wide_vf" 25
clip gig/close/B001.mp4 close.mp4 3 27 "$close_vf" 25
clip gig/close/B002.mp4 close.mp4 34 24 "$close_vf" 25
clip gig/phone/P001.mp4 phone.mp4 8 37 "$phone_vf" 30

cd gig
"$bin" import gig.multicam.json rec/room.wav wide/* close/* phone/* >/dev/null
step="shift+right 150"
ten="$step $step $step $step $step $step $step $step $step $step"
# Ten seconds in, play and switch like an operator would, stop, save.
"$bin" gig.multicam.json --smoke ../multicam.ppm \
    "500 $ten space 2500 2 2500 3 2000 1 2500 2 2000 3 1500 1 1800 2 1200 space 400 ctrl+s 400"
"$bin" gig.multicam.json --smoke ../multicam-sync.ppm \
    "500 $ten $step $step $step $step $step $step $step $step f2 500"
# The Look panel with a correction on the close camera, and the export
# window with a range marked.
"$bin" match gig.multicam.json close wide >/dev/null 2>&1 || true
"$bin" gig.multicam.json --smoke ../multicam-look.ppm \
    "500 $ten $step $step $step $step $step $step $step $step click@334,19 600"
"$bin" gig.multicam.json --smoke ../multicam-export.ppm \
    "500 $ten i $ten $step $step $step o 300 click@196,19 600"
cd ..
for shot in multicam multicam-sync multicam-look multicam-export; do
    magick "$shot.ppm" "$root/docs/screenshots/$shot.png"
    echo "docs/screenshots/$shot.png"
done
