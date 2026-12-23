#!/bin/sh
# End-to-end export check: tests/e2e.sh TRIMMER_E2E_BINARY WORK_DIR
#
# Generates small clips, exports two segments from each through
# trimmer_e2e, and verifies the result by content, not just by count:
# every output frame is hashed (-f framemd5) and must either equal the
# source frame expected at that position (stream-copied) or equal no
# source frame at all (re-encoded). A frame that equals a *different*
# source frame is a misplaced copy, which a frame count never notices.
# Exit 77 = skipped (no ffmpeg, or no x264/x265 encoder in it).
set -u

BIN=$1
WORK=$2
case $BIN in /*) ;; *) BIN=$PWD/$BIN ;; esac  # the script cds into WORK
FFMPEG=${SVT_FFMPEG:-${TRIMMER_FFMPEG:-ffmpeg}}
FFPROBE=${SVT_FFPROBE:-${TRIMMER_FFPROBE:-ffprobe}}

# Without the tools this is a skip (77) on a developer's machine and a
# failure where they are known to be there (CI sets SVT_REQUIRE_TOOLS).
skip() { echo "skip: $1"; [ -z "${SVT_REQUIRE_TOOLS:-}" ] || exit 1; exit 77; }
command -v "$FFMPEG" >/dev/null 2>&1 || skip "no ffmpeg"
encoders=$("$FFMPEG" -hide_banner -encoders 2>/dev/null)
for enc in libx264 libx265 aac; do
    echo "$encoders" | grep -q " $enc " || skip "no $enc"
done

rm -rf "$WORK"
mkdir -p "$WORK"
cd "$WORK" || exit 1

SEG1=40:110
SEG2=200:330
FRAMES=450
fails=0

gen() {  # gen OUTPUT ENCODER-ARGS...
    out=$1
    shift
    "$FFMPEG" -v error -y -f lavfi -i "testsrc2=size=320x180:rate=30" \
        -f lavfi -i "sine=frequency=440:sample_rate=48000" \
        -frames:v $FRAMES -shortest -c:a aac "$@" "$out" ||
        { echo "FAIL: could not generate $out"; exit 1; }
}

hashes() {  # one md5 per decoded video frame
    "$FFMPEG" -v error -i "$1" -map 0:v:0 -f framemd5 - |
        grep -v '^#' | sed 's/.*, *//'
}

# check SOURCE OUTPUT EXPECT_COPIED(yes|no) FIRST:LAST...
# Hash check of the stream-copied frames, plus a clean decode.
check() {
    src=$1 out=$2 want_copy=$3
    shift 3
    hashes "$src" >src.md5
    hashes "$out" >out.md5
    : >want.idx
    for range in "$@"; do
        seq "${range%:*}" $((${range#*:} - 1)) >>want.idx
    done
    result=$(awk '
        FILENAME == ARGV[1] { if (!($1 in at)) at[$1] = FNR - 1; next }
        FILENAME == ARGV[2] { want[FNR - 1] = $1; next }
        {
            if (!($1 in at)) next
            if (at[$1] == want[FNR - 1]) copied++; else misplaced++
        }
        END { printf "%d %d", copied + 0, misplaced + 0 }
    ' src.md5 want.idx out.md5)
    set -- $result
    decode=$("$FFMPEG" -v error -i "$out" -map 0:v:0 -f null - 2>&1)
    verdict=ok
    if [ "$2" != 0 ]; then
        verdict="FAIL: $2 copied frames in the wrong place"
    elif [ -n "$decode" ]; then
        verdict="FAIL: video decode errors: $decode"
    elif [ "$want_copy" = yes ] && [ "$1" = 0 ]; then
        verdict="FAIL: nothing was stream-copied"
    elif [ "$want_copy" = no ] && [ "$1" != 0 ]; then
        verdict="FAIL: copy-spliced a source that must re-encode whole"
    fi
    echo "  $out: $1 frames copied in place: $verdict"
    [ "$verdict" = ok ] || fails=$((fails + 1))
}

# run NAME SOURCE EXPECT_COPIED EXPECT_OPEN_GOP
run() {
    name=$1 src=$2 want_copy=$3 want_open=$4
    echo "== $name ($src)"
    info=$("$BIN" "$src" "out_$name" $SEG1 $SEG2)
    status=$?
    echo "$info" | sed 's/^/  /'
    if [ $status != 0 ]; then
        echo "  FAIL: export or frame placement (exit $status)"
        fails=$((fails + 1))
        return
    fi
    case $info in
    *"open_gop=$want_open "*) ;;
    *)
        echo "  FAIL: expected open_gop=$want_open"
        fails=$((fails + 1))
        ;;
    esac
    stem=${src%.*}
    ext=${src##*.}
    check "$src" "out_$name/merged.$ext" "$want_copy" $SEG1 $SEG2
    check "$src" "out_$name/${stem}_001.$ext" "$want_copy" $SEG1
    check "$src" "out_$name/${stem}_002.$ext" "$want_copy" $SEG2
}

X264="-c:v libx264 -preset veryfast -bf 2 -g 30 -pix_fmt yuv420p"
X265="-c:v libx265 -preset veryfast -bf 3 -g 30 -pix_fmt yuv420p10le"

gen h264.mp4 $X264
gen h264_open.mp4 $X264 -x264-params open-gop=1
gen hevc.mp4 $X265 -x265-params log-level=error:open-gop=0
gen hevc_open.mkv $X265 -x265-params log-level=error:open-gop=1
gen mpeg2.mkv -c:v mpeg2video -q:v 4 -g 15 -c:a mp2
# Cameras reorder less than the libx264 the edges are re-encoded with:
# no B-frames at all, or one. The parts must still line up in time.
gen h264_nob.mp4 -c:v libx264 -preset veryfast -bf 0 -g 30 -pix_fmt yuv420p
gen h264_b1.mp4 -c:v libx264 -preset veryfast -bf 1 -g 30 -pix_fmt yuv420p
# Matroska doesn't seek by PTS: with B-frames a plain copy seek starts a
# GOP early (the verified seek in cutter.cpp exists for these).
"$FFMPEG" -v error -y -i h264.mp4 -c copy h264_mkv.mkv
"$FFMPEG" -v error -y -i hevc.mp4 -c copy hevc_mkv.mkv
"$FFMPEG" -v error -y -i h264.mp4 -c copy h264_mov.mov
# A subtitle track must be left out, not break the re-encoded parts.
printf '1\n00:00:01,000 --> 00:00:09,000\nhello\n' >subs.srt
"$FFMPEG" -v error -y -i h264.mp4 -i subs.srt -map 0 -map 1 -c copy \
    -c:s srt h264_subs.mkv
# MPEG-TS/PS can't be cut exactly and must be refused, not exported wrong.
"$FFMPEG" -v error -y -i h264.mp4 -c copy h264_ts.ts
"$FFMPEG" -v error -y -i mpeg2.mkv -c copy mpeg2_ps.mpg

run h264 h264.mp4 yes 0
run h264_open h264_open.mp4 no 1
run hevc hevc.mp4 yes 0
run hevc_open hevc_open.mkv no 1
run mpeg2 mpeg2.mkv no 1
run h264_mkv h264_mkv.mkv yes 0
run hevc_mkv hevc_mkv.mkv yes 0
run h264_mov h264_mov.mov yes 0
run h264_subs h264_subs.mkv yes 0
run h264_nob h264_nob.mp4 yes 0
run h264_b1 h264_b1.mp4 yes 0

# In and out points a frame or two off a keyframe: every frame placed
# and timed exactly all the same. (Whole segments of a few frames are
# not in here: merged, one can start a fraction of a frame late. See
# finding 13 in core/CLAUDE.md.)
for src in h264.mp4 h264_nob.mp4 hevc.mp4; do
    echo "== short edges ($src)"
    info=$("$BIN" $src out_short 58:152 209:241 299:331) ||
        { echo "  FAIL: short edges on $src"; fails=$((fails + 1)); }
    echo "$info" | sed 's/^/  /'
done

# The sound: in step with the picture, as long as the picture, and not
# disturbed where a segment's parts meet. The clip is silent but for two
# half-second tones, one inside each segment, which say where the sound
# sits; a steady hum under them would show any dropout as a silence.
# sound OUTPUT ONSET... (seconds at which a tone must begin)
sound() {
    out=$1
    shift
    log=$("$FFMPEG" -v info -i "$out" -map 0:a:0 \
        -af "highpass=f=600,silencedetect=noise=-30dB:d=0.05" \
        -f null - 2>&1)
    got=$(echo "$log" | sed -n 's/.*silence_end: \([0-9.]*\).*/\1/p' | tr '\n' ' ')
    hum=$("$FFMPEG" -v info -i "$out" -map 0:a:0 \
        -af "lowpass=f=300,silencedetect=noise=-40dB:d=0.004" \
        -f null - 2>&1 | grep -c silence_start)
    # Lengths from what is in the file (Matroska keeps none per stream):
    # video frames at 30 a second, audio packets of 1024 samples at 48 kHz.
    lens=$("$FFPROBE" -v error -count_packets -show_entries \
        stream=codec_type,nb_read_packets -of csv=p=0 "$out" |
        awk -F, '$1 == "video" { v = $2 / 30 } $1 == "audio" { a = $2 * 1024 / 48000 }
                 END { printf "%.4f %.4f", v, a }')
    warn=$("$FFMPEG" -v warning -i "$out" -f null - 2>&1 |
        grep -i -m1 'monoton\|invalid\|error\|missing')
    verdict=$(echo "$got|$*|$lens|$hum" | awk -F'|' '
        function abs(x) { return x < 0 ? -x : x }
        {
            n = split($1, g, " "); m = split($2, w, " ")
            split($3, d, " ")
            # The end of the file ends a silence too: not a tone.
            if (n == m + 1 && abs(g[n] - d[2]) < 0.05) n = m
            if (n != m) { print "FAIL: tones at [" $1 "], wanted [" $2 "]"; exit }
            for (i = 1; i <= n; i++)
                if (abs(g[i] - w[i]) > 0.012) {
                    print "FAIL: tone at " g[i] " s, wanted " w[i]; exit
                }
            if (abs(d[1] - d[2]) > 0.045) {
                print "FAIL: picture " d[1] " s, sound " d[2] " s"; exit
            }
            # One gap is allowed for each cut between segments (m - 1).
            if ($4 + 0 > m - 1) { print "FAIL: " $4 " dropouts in the sound"; exit }
            print "ok"
        }')
    [ -z "$warn" ] || verdict="FAIL: $warn"
    echo "  $out: tones at [$got] picture/sound [$lens]: $verdict"
    [ "$verdict" = ok ] || fails=$((fails + 1))
}
TONES="0.2*sin(2*PI*100*t)+0.4*sin(2*PI*2000*t)*(between(t,2,2.5)+between(t,8,8.5))"
"$FFMPEG" -v error -y -f lavfi -i "testsrc2=size=320x180:rate=30" \
    -f lavfi -i "aevalsrc='$TONES':s=48000" -frames:v $FRAMES -shortest \
    $X264 -c:a aac -b:a 160k tones.mp4 ||
    { echo "FAIL: could not generate tones.mp4"; exit 1; }
"$FFMPEG" -v error -y -i tones.mp4 -c copy tones_mkv.mkv
# Segment 1 is frames 40 to 110 (1.3333 s to 3.6667 s), segment 2 frames
# 200 to 330 (from 6.6667 s): the tones at 2 s and 8 s land here.
for src in tones.mp4 tones_mkv.mkv; do
    echo "== sound ($src)"
    "$BIN" $src out_tones $SEG1 $SEG2 >/dev/null ||
        { echo "  FAIL: export of $src"; fails=$((fails + 1)); }
    sound "out_tones/merged.${src##*.}" 0.6667 3.6667
    sound "out_tones/${src%.*}_001.${src##*.}" 0.6667
    sound "out_tones/${src%.*}_002.${src##*.}" 1.3333
done

case $("$BIN" h264_subs.mkv out_subs_info $SEG1) in
*"dropped=[1 subtitle]"*) ;;
*)
    echo "FAIL: subtitle stream not reported as dropped"
    fails=$((fails + 1))
    ;;
esac
if "$FFPROBE" -v error -show_entries stream=codec_type -of csv=p=0 \
    out_h264_subs/merged.mkv | grep -q subtitle; then
    echo "FAIL: subtitle stream leaked into the export"
    fails=$((fails + 1))
fi

for src in h264_ts.ts mpeg2_ps.mpg; do
    echo "== refused ($src)"
    case $("$BIN" $src out_refused $SEG1 $SEG2) in
    *"export failed: MPEG-TS/PS recordings"*) echo "  refused: ok" ;;
    *)
        echo "  FAIL: $src was not refused"
        fails=$((fails + 1))
        ;;
    esac
done

if [ "$fails" != 0 ]; then
    echo "$fails check(s) failed"
    exit 1
fi
echo "all export checks passed"
