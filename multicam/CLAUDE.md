# multicam/CLAUDE.md

**Simple Multicam Editor.** Take several recordings of one event (2+
cameras, an optional separate audio recorder, random phone clips), sync
them, live-switch between angles during playback, tweak the cut points,
and export one full-length edit rendered from the original files.

First real use: a school Christmas play. The brief: capture the whole
thing, no reels, no fancy edits.

## Scope

In scope:
- Import files, probe them, sync them by audio, build proxies
- Grid preview of all angles in sync
- Live switching (number keys) during playback, then tweaking: move a
  boundary, reassign a segment's angle
- Export of the full programme from the originals, with one continuous
  master audio track

Out of scope (do not add):
- Trimming, deleting time, ripple, gaps. The trimmer does that.
- Transitions, titles, effects, grading, per-angle audio mixing
- Any LLM/AI. Sync is deterministic signal processing.

## Status

Milestone 1 is done: import, probe, device grouping, sync, project file,
tests, driven from a command line. There is no UI yet.

```sh
multicam import play.multicam.json rec/take.wav camA/*.MP4 phone=clip.mov
multicam show play.multicam.json
```

Modules:
- `fft.h`: radix-2 FFT. Deliberately not a dependency.
- `sync.{h,cpp}`: audio decode and `align()`.
- `project.{h,cpp}`: the data model, time mapping, coverage, import,
  placement on the timeline, project file.
- `main.cpp`: the CLI. Becomes the app's entry point in milestone 2.

## Workflow

1. **Import.** Probe each file, group clips by device (one tile per
   device), sync, build proxies, save the project. Cancellable, with
   progress.
2. **Review sync.** Each source shows its confidence. Low-confidence
   sources are flagged for a manual fix: a nudge (frames for video, ms for
   audio), or "align this source's current frame to the playhead" when
   sync failed outright or the source has no audio.
3. **Live switch.** Play the grid and press 1-9 to switch angle. A
   recording pass replaces the cuts between where playback started and
   where it stopped; at the stop point the angle that was there before
   resumes. A configurable reaction offset (default about 0.2 s) moves
   recorded cuts earlier.
4. **Tweak**, on the cut track, never on time:
   - Move a cut: drag it, or nudge it ±1 and ±10 frames
   - Add a cut: press a number while paused; the angle changes at the
     playhead
   - Remove a cut: delete it, and the segment merges into the previous one
   - Change an angle: select a segment and press a number
   - Review: jump to the previous or next cut and play from about 2 s
     before it
   - Auto-replay: after every nudge, replay from about 2 s before the cut
     to 1 s after. Pre-roll and post-roll configurable; any play/pause or
     other edit stops it
   - Undo/redo for every action
5. **Export.**

## Data model

Project file: `<name>.multicam.json`, next to the media.

```json
{
  "version": 1,
  "output": { "fps": "25/1", "width": 1920, "height": 1080,
              "main_device": "camA" },
  "master_audio": "take",
  "sync_reference": "take",
  "sources": [
    { "id": "C0001", "device": "camA", "path": "camA/C0001.MP4",
      "probe": { "has_video": true, "has_audio": true, "duration": 3541.2,
                 "start_time": 0.0, "fps": "25/1",
                 "width": 1920, "height": 1080 },
      "offset": 30.0, "rate": 1.0, "confidence": 24.1, "nudge": 0.0 }
  ],
  "cuts": [ { "frame": 0, "angle": "camA" },
            { "frame": 1059, "angle": "phone" } ]
}
```

- **Global time is the main camera's clock**, 0 at the programme start,
  with the main camera's clips on whole output frames at rate 1. Copied
  video can be neither rate-corrected nor shifted by part of a frame, so
  everything else, the master audio included, is fitted to the main
  camera. `place_on_timeline` does this.
- Mapping: `source_time = (t - offset) * rate + nudge`, in
  `source_time()` / `global_time()` and nowhere else. Source time counts
  from the file's `start_time`, as mpv and `-ss` do.
- A **source** is one file; a **device** is an angle. A device's clips
  share one tile. Grouping on import: explicit `DEVICE=file`, else the
  parent folder when the files come from several folders, else the file
  name.
- `cuts` are angle changes at **output frame numbers**, sorted, the first
  at frame 0, each naming a device. Segments are implied. No two
  neighbouring cuts may name the same angle; every edit normalises.
- **Programme**: the master audio's span. The master is the longest
  audio-only source, else the longest source with audio; it is also the
  sync reference.
- **Coverage**: `coverage(project, device, frame)`. A cut may only go to an
  angle that has a picture at that frame; dragging a cut clamps to
  coverage. Where a segment outlives its clip (a phone clip ends, or a
  later sync nudge moved it) the programme shows black, and the UI marks
  that stretch.

## Sync

Everything is correlated against the reference, on mono 8 kHz audio
decoded once per file (`aresample=8000:async=1:first_pts=N` pins sample 0
to the file's start time; raw PCM has no timestamps, so a late-starting
audio stream would otherwise read as early).

1. **Coarse:** onset envelope at 100 Hz (the rise in RMS level per 10 ms),
   cross-correlated over the full range. It only says where to look.
2. **Fine:** GCC-PHAT in up to 100 windows of about 8 s spread across the
   overlap, each searched ±0.5 s around the coarse lag, with parabolic
   sub-sample interpolation. A Theil-Sen line through the per-window lags
   gives offset and clock rate together.

- Windows are short on purpose: a 50 ppm clock difference smears a 30 s
  window's peak by 12 samples.
- **Rate** is fitted only when the good windows span a minute or more.
  Shorter clips get rate 1.
- **Confidence** is the median over the fine windows of peak / next-best
  peak. Below `audiosync::MIN_CONFIDENCE` (3.0) the source is flagged. The
  coarse peak is not a confidence: two unrelated recordings that both
  start with a click line up on it. The threshold was set on synthetic
  audio (unrelated about 1, matched 15+); a reverberant hall will sit
  lower, so revisit it with real recordings.
- **Known limitation:** sound travels about 3 ms per metre, so a phone at
  the back of the hall reads 1-2 frames late. The manual nudge covers it.
- The main camera's second and later clips snap to the frame grid
  independently, costing up to half a frame of sync each.
- If no single source covers the whole event, chaining offsets through
  overlapping clips is v2.

## Proxies (milestone 2)

Built on import, cached in `proxies/` next to the project, keyed by a hash
of the source file plus the proxy settings. Preview only, never exported.

- Constant frame rate at the project fps. Phones record variable frame
  rate, so this step matters.
- Every proxy has the same tile size (e.g. 960x540), scaled and padded,
  rotation applied. Smaller tiles when there are more than four angles.
- H.264 with a short GOP (`-g 12`) for fast seeking.
- Timestamps start at 0 and keep the source's duration.
- The source's `rate` is baked in (`setpts`), so an hour-long angle
  doesn't drift by frames in the preview.
- Video only. The master audio gets its own audio-only proxy.

## Preview (milestone 2; verified on mpv 0.42)

Use **one** libmpv instance. Never one player per angle: separate
instances have separate clocks and drift apart.

Generate an EDL with one `!new_stream` per device and one for the master
audio. Use a source `start` offset for a device that started early, a
black filler segment for one that started late or for gaps between clips,
and trailing filler so a finished clip shows black instead of freezing.

```
# mpv EDL v0
A.mkv
!new_stream
black.mkv,0,3
B.mkv
black.mkv,0,5
!new_stream
C.mkv,2
!new_stream
master.wav
```

Stack with `lavfi-complex` and route only the master audio:
`[vid1][vid2][vid3]hstack=inputs=3[vo];[aid4]anull[ao]` (`xstack` for a
grid). Rendered with `mpv --o` from clips with burnt-in global timecode:
every tile was on the same frame at 1, 2.96, 3.04, 5, 8.96, 9.04 and
11 s, across filler boundaries on both sides, and the output carried the
master audio only.

- Draw the active-tile highlight and the labels in ImGui over the video.
  Don't change `lavfi-complex` at runtime.
- `lavfi-complex` needs CPU frames: software decoding, or copy-back.
- Still to measure: decode load with 4-6 tiles.

No program monitor in v1. Highlight the active tile while switching, and
play cut segments by seeking the grid.

## Export (milestone 4)

- Output format comes from the main camera: codec, profile, resolution,
  fps, pixel format.
- For each segment, map its frames to the source file, then:
  - **Main camera:** the smart-render path in `core/` (stream-copy between
    keyframes, re-encode only the edges; whole-segment re-encode for
    open-GOP sources).
  - **Other angles:** full re-encode with `core/`'s matched encode
    parameters, scaled and padded to the output size, forced to the output
    fps. Seek to the mapped start; the rate is ignored within a segment
    (50 ppm over a minute is 3 ms).
  - **No coverage:** black.
- Every part is an MPEG-TS intermediate bounded by `-frames:v N`, joined
  with the `concat:` protocol like the trimmer's. Spiked on ffmpeg 9.1: a
  copied main-camera run, a 30 fps portrait phone segment re-encoded to
  match, and another copied run joined to exactly 250 frames with
  monotonic DTS, a clean decode and the right pictures either side of both
  joins. (The concat demuxer also coped with that simple case; the TS
  route stays because `core/` already produces and trusts it.)
- Master audio: mapped through its `rate` (resampled) and offset, trimmed
  or padded to the programme, muxed over the joined video. Copied when it
  needs no change, otherwise encoded.
- Cache intermediates by segment plus settings, so after a tweak only
  changed segments render. Progress and cancel per part.
- HDR phone clips into an SDR main camera need tone mapping. Decide when a
  real clip shows up; until then fail loudly rather than export washed-out
  pictures.
- The final file stays trimmer-friendly: CFR, closed GOP (explicit for
  x265), mp4 or mkv, never MPEG-TS.

## Tests

`multicam_tests` (`tests/test_multicam_*.cpp`):

- **Sync:** synthetic programmes (random bursts of band-limited noise)
  re-recorded at known offsets and clock rates with added noise. Offsets
  land within 0.5-1 ms, a 50 ppm rate within 3 ppm over 500 s. Unrelated
  audio, silence, and two recordings sharing only a start click come back
  as low confidence. One case builds real files with ffmpeg and runs
  import and sync end to end.
- **Mapping and placement:** offset, rate, nudge; the change to the main
  camera's clock keeps every source's sync; frame-grid snapping; coverage;
  project file round-trip and validation.
- **Preview (to add):** clips with burnt-in global time, rendered through
  the EDL + stack with `mpv --o`, tiles checked at several times.
- **Export (to add):** from a cut list, export, then compare frames at and
  around each cut with the originals at the mapped times. Pictures, not
  counts.

## Milestones

1. ~~Import, probe, device grouping, sync, project JSON, tests~~ done
2. Proxies, grid preview (EDL + lavfi-complex), the app window
3. Live switching, cut track, tweaking, undo/redo
4. Export (smart-render main camera, re-encode others, join, master audio)

## Shoot-day notes (for the user, not the code)

- Same frame rate on all cameras (25p)
- Clap where every camera can see it at the start and after breaks
- Keep cameras rolling
- Get parents' original files, not WhatsApp copies
- One folder per camera when copying files off the cards
