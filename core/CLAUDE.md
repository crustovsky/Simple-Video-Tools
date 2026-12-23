# core/CLAUDE.md

Shared by every tool. UI-free, under test (`tests/test_core.cpp` for
the subprocess runner and the binary lookup, `test_cutter.cpp` and the
export e2e for the cutter).

- `paths.{h,cpp}`: the single binary resolver. `SVT_FFMPEG` /
  `SVT_FFPROBE` env override (the older `TRIMMER_*` names still work), then next to the executable (release
  tarballs ship ffmpeg there), then PATH.
- `subprocess.{h,cpp}`: POSIX fork/exec runner. Captured or streamed stdout
  (ffmpeg `-progress`), a raw-chunk sink for PCM. Cancel sends SIGTERM,
  then SIGKILL two seconds later by the clock (not by loop rounds: poll
  returns at once while the child writes). However `run` is left, a
  callback throwing included, the child is killed and reaped; and
  `PR_SET_PDEATHSIG` takes children down with a crashed app. Pipe
  fds are O_CLOEXEC from birth (a cross-thread fork could otherwise leak a
  write end and hang the poll loop); children get /dev/null as stdin
  (ffmpeg reads keys from the terminal).
- `cutter.{h,cpp}`: probe, keyframe scan, open-GOP scan, `plan_segment`,
  and the smart-render export.
- `segment.h`: a kept `[in, out)` frame range.

## Smart render

Goal: never re-encode the whole file. Per kept segment: re-encode the head
(in-point to the first interior keyframe), stream-copy the body (keyframe
to keyframe), re-encode the tail (last interior keyframe to out-point).
The whole segment is re-encoded only when no keyframe lies inside it.
In/out points are frame-accurate; keyframes only drive copy versus
re-encode.

## Export pipeline findings (hard-won; preserve all)

1. **Frame-exact cuts need `-frames:v N`, not durations.** `-t`/`-to`
   overshoot under B-frame reordering. Every part is bounded by an exact
   frame count, with an input `-ss` seek.
2. **Join via MPEG-TS intermediates + the `concat:` protocol**, not the
   concat demuxer (which produced duplicate/non-monotonic DTS at
   copy/re-encode joins). ffmpeg auto-inserts `h264_mp4toannexb` /
   `aac_adtstoasc`.
3. **Preserve colour + pixel format on re-encode**: pass `-pix_fmt` and
   `-color_primaries/-trc/-colorspace/-range` from probe, or 10-bit HDR
   heads/tails drop to 8-bit SDR and clash with the copied body.
4. **Rotation**: `-noautorotate` on re-encode (keep encoded geometry),
   re-apply via `-display_rotation` (an input option) on the final mux.
   MPEG-TS strips the rotate tag and ffmpeg 8+ ignores it anyway.
5. **Open-GOP HEVC can't be copy-spliced** (CRA keyframes with RASL leaders
   dangle after a splice). Detect by sampling about 12 s of NAL headers
   once at load; open-GOP sources re-encode each kept segment whole (each
   then starts on a clean IDR and concats fine).
6. **CFR is assumed everywhere** (frame to time is `frame / fps`). Probe
   flags VFR (avg vs nominal rate differing by more than 0.5%) and the UI
   warns on load. Timestamp-based positions are deliberately not attempted.
7. **A copy seek is verified before it is used.** An input `-ss` only
   promises "a keyframe near here". For containers that don't seek by PTS
   (Matroska, so every OBS recording) ffmpeg backs the target off by 3/23 s
   when the stream has B-frames, and a stream copy then starts a whole GOP
   early: right frame count, wrong frames. Each copy part first sends one
   packet through `-copyts -f framecrc` and reads back where it landed; a
   few targets from the keyframe to half a second past it are tried, and a
   body with no provably exact seek is re-encoded instead
   (`verified_copy_seek`). Never model ffmpeg's seek rules by container or
   version.
8. **MPEG-TS and MPEG-PS sources are refused** (`seeks_imprecisely`; the
   message suggests a remux to mkv). They have no seek index, so nothing
   short of decoding from the start is exact. The same streams in mkv/mp4
   cut fine.
9. **Keyframe times are rebased onto the first video frame.** Packet
   timestamps are absolute; frame numbers, mpv and `-ss` count from the
   file start. Zero for mp4/mkv, which is why it went unnoticed.
10. **The H.264 open-GOP check greps for `recovery_frame_cnt`**, the syntax
    element name, not the section heading: ffmpeg 9 renamed the heading in
    `trace_headers` output and the old match silently classified every
    open-GOP H.264 source as closed.
11. **Parts map the first video stream and the audio only**
    (`-map 0:v:0 -map 0:a?`). Subtitle, data and cover-art streams can't go
    through the TS intermediates; `VideoInfo::dropped_streams` names what
    is left out.
12. **Parts are joined by decode time, so every part must lead its
    pictures by the same amount.** ffmpeg places a part by making its
    first DTS follow the previous part's last. Pictures only line up if
    first PTS minus first DTS (the encoder's reorder delay) is the same
    in every part, and it isn't: nothing for a camera without B-frames,
    one frame for many, two for the libx264 edges, less for an edge too
    short to fill the delay. Every such join put two frames on one
    timestamp and left a hole at the next: all frames present, in order,
    wrongly timed, on most real cameras. `uniform_lead_args` moves each
    part's DTS back until it leads by eight frames (`setts`; `pts=PTS`
    must be spelled out or setts rewrites the PTS as well).
13. **A part of a few frames can't be placed reliably.** ffmpeg only
    notices where the next part begins when timestamps jump back more
    than 0.1 s, so a shorter part was laid over its neighbour; and in a
    part that short the demuxer hands over audio before video, so the
    placement is taken from the audio and lands a fraction of a frame
    off. Two measures: every other part is stamped 100 s away
    (`-output_ts_offset`) so the boundary is never missed, and
    `plan_segment` lets a head or tail under a quarter of a second take
    the neighbouring GOP with it. What remains: a whole segment under a
    quarter of a second, in a merged export, can start up to one audio
    frame late (picture and sound together). (Written when parts
    carried audio. They no longer do, see 14; the segment intermediates
    of a merged export do, and alternate in the same way.)
14. **The sound is cut once per kept segment, never per part.** Parts
    used to carry their audio. Audio packets don't end where video
    frames do, so each part's sound ran past its picture, and at every
    join *inside* a segment (head, body, tail) the surplus was laid in.
    Measured on a steady tone: a dropout of a few hundredths of a second
    at each such join, tones up to 21 ms off and heard twice, and a
    sound track 160 ms longer than the picture over two segments; the
    head and tail sound was also re-encoded for nothing. Now parts are
    video only and `mux_segment` joins a segment's parts with its sound
    taken from the source in one stream copy (`-ss in -t length`, with
    `-copypriorss 0`: without it the copy starts at the video keyframe
    before the in-point, up to a GOP early, and the muxer pushes the
    picture late by as much). Sound is never encoded. What remains is
    at a segment's own ends, where the cut is: it starts on the first
    packet at or after the in-point and ends with the packet crossing
    the out-point, each under one packet (about 20 ms) from the
    picture's edge, and tied to it by timestamps, so nothing adds up.
    `tests/e2e.sh` holds this with two tones over a hum ("sound").

Re-encode params: source codec family (libx264/libx265/...), matched
pix_fmt + colour tags, CRF 18 VBV-capped at 1.5x the source video bitrate
when ffprobe reports one.

Codec scope is TS-carriable only: video h264/hevc/mpeg1-2, audio
aac/ac3/eac3/mp3/mp2. Anything else fails loudly (`assert_supported`).
MPEG-1/2 video re-encodes via the native encoders (`-q:v 2`) and is treated
as open-GOP, so its segments re-encode whole.

Exports write to hidden `.part` names (real extension kept last so ffmpeg
still infers the container) and rename into place only after the whole
export succeeded; cancel or failure removes them. Intermediates live in a
hidden dir next to the output, not on a tmpfs /tmp.

**Sound at a cut:** audio is copied, so it is cut at packet granularity:
where two kept segments meet in a merged file the sound of the first can
run up to a packet (about 20 ms) into the second's, or leave as much
silence. Inside a segment it is continuous (finding 14). Sample-exact
cuts would mean encoding the sound, which the tool does not do.

## Tests

`trimmer_tests` covers `plan_segment` (every plan must tile the kept range
exactly, copy body on keyframes) and `assert_supported`. `export_e2e` cuts
generated clips per codec/container with the installed ffmpeg and compares
every stream-copied frame by `-f framemd5` hash with the source frame it
must be, and every frame by picture against its neighbourhood in the
source, and requires each frame's presentation time to be exactly one
frame after the last. Findings 7 to 10 all shipped while exports had
exactly the right number of frames, and 12 and 13 while every frame was
the right picture in the right order; add a clip there for any new source
type before trusting it (the clips include streams with no and with one
B-frame, because the edges' own libx264 settings hide finding 12). Decode test clips with `-fps_mode passthrough`, or ffmpeg's frame
duplication fakes offsets.

## Re-encoded audio

Parts that are re-encoded take the source audio's bitrate (`-b:a`, from
the probe; 192k when the source doesn't say), not the encoder's default,
which for AAC is 128k whatever came in. This matters most for open-GOP
and MPEG-1/2 sources, where every kept segment is re-encoded whole; the
trimmer says so when such a source is loaded.
