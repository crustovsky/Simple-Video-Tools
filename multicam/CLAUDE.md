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

Milestones 1 to 3 are done: import, sync, project file, proxies, the
grid preview, live switching and cut editing with undo. Export is next.
Import still happens on the command line.

```sh
multicam import play.multicam.json rec/take.wav camA/*.MP4 phone=clip.mov
multicam show play.multicam.json
multicam proxies play.multicam.json      # optional; the editor does it too
multicam play.multicam.json              # the editor
multicam play.multicam.json --smoke out.ppm ["KEYS"]
```

`--smoke` is the UI's self-test: the window stays hidden and the last
frame drawn is written as a PPM. Without KEYS it plays three seconds.
With KEYS it runs a script: a number waits that many milliseconds,
`click@X,Y` clicks, anything else is a key (`space`, `2`, `comma`,
`shift+period`, `ctrl+s`, `f2`, ...), e.g.
`"home 300 space 3000 2 2000 1 1500 space 300 ctrl+s 300"`. Then read the
saved project and the screenshot. This is how every interaction below was
checked; use it after any change to `app.cpp`.

Modules:
- `fft.h`: radix-2 FFT. Deliberately not a dependency.
- `sync.{h,cpp}`: audio decode and `align()`.
- `project.{h,cpp}`: the data model, time mapping, coverage, import,
  placement on the timeline, project file.
- `proxy.{h,cpp}`: proxy cache, the mpv EDL, the stacking graph.
- `edit.{h,cpp}`: cut-list operations, coverage ranges, undo history.
- `app.{h,cpp}`: the editor window (uses `ui/`).
- `main.cpp`: entry point and the shell subcommands.

## Workflow

1. **Import.** Probe each file, group clips by device (one tile per
   device), sync, build proxies, save the project. Cancellable, with
   progress.
2. **Review sync.** Each source shows its confidence. Low-confidence
   sources are flagged for a manual fix: a nudge (frames for video, ms for
   audio), or "align this source's current frame to the playhead" when
   sync failed outright or the source has no audio.
3. **Live switch.** Play the grid and press 1-9 (or click a tile). The
   pass starts at the first switch, not where playback started, so
   playing through without touching anything changes nothing. It is
   written into the cut list when playback stops, and at the stop point
   the angle that was there before resumes. A reaction offset (default
   0.2 s) moves each recorded cut earlier.
4. **Tweak**, on the cut track, never on time. "The cut" is the one that
   starts the segment under the playhead:
   - Add a cut: a number while paused changes the angle from the playhead
     to the next cut
   - Change an angle: Shift+number changes the whole segment
   - Move the cut: drag it on the track, or `,` / `.` for one frame
     (Shift: ten)
   - Remove the cut: Delete; the segment joins the previous one
   - Review: Up/Down jump between cuts, Enter replays the cut from 2 s
     before to 1 s after and comes back
   - Auto-replay: every `,` / `.` replays the cut the same way. Edits
     made during a replay apply to that cut, and any transport key stops
     it
   - Undo/redo for every action, including a whole live pass and a whole
     drag as one step
   - Reaction offset and the replay times are sliders in "Sync &
     settings" (F2). They are not saved; add them to the project file
     only if the defaults turn out wrong in use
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
  neighbouring cuts name the same angle: every operation in `edit.h`
  normalises.
- **Programme**: the master audio's span. The master is the longest
  audio-only source, else the longest source with audio; it is also the
  sync reference.
- **Coverage**: `coverage(project, device, frame)`. A cut may only go to an
  angle that has a picture at that frame; moving a cut stops where its
  angle's picture does. Where a segment outlives its clip (a phone clip
  ends, or a later sync nudge moved it) the programme shows black, and
  the track darkens that stretch.
- **Nudges** are edits like any other (undoable). Video is nudged in
  whole frames, audio-only sources in milliseconds. A nudge lays the
  preview out again; nudging the master audio rebuilds its proxy.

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

## Proxies

Built on import, cached in `proxies/` next to the project, keyed by a hash
of the source file plus the proxy settings. Preview only, never exported.

- Constant frame rate at the project fps. Phones record variable frame
  rate, so this step matters.
- Every proxy has the same tile size (e.g. 960x540), scaled and padded,
  rotation applied. Smaller tiles when there are more than four angles.
- H.264 with a short GOP (`-g 12`) for fast seeking.
- Timestamps start at 0 (`fps=...:start_time=0` pads a video stream that
  starts late), so proxy time is source time over `rate`.
- The source's `rate` is baked in (`setpts`), so an hour-long angle
  doesn't drift by frames in the preview.
- Video only. The master audio becomes one FLAC on the programme's
  clock, starting at global 0 and exactly the programme long.
- A clip sits on the nearest output frame, so an angle can be up to half
  a frame off in the preview. The export maps time exactly.

## Preview (verified on mpv 0.42)

Use **one** libmpv instance. Never one player per angle: separate
instances have separate clocks and drift apart.

`edl_text()` writes an EDL with one `!new_stream` per device and one for
the master audio: a source `start` offset for a device that started
early, black filler for one that started late and between clips, and
trailing filler so a finished clip shows black instead of freezing.
`lavfi_graph()` stacks them: `[vid1][vid2][vid3]xstack=...[vo];
[aid1]anull[ao]`.

Two rules the end-to-end test forced; break either and the grid runs
frames late:

- **A change of file never sits exactly on a frame's timestamp.** Float
  rounding then decides it, and mpv holds the old file one frame too
  long. Boundaries sit 1 ms before their frame.
- **Every stream stays on the frame grid across a change, filler
  included.** A stream 1 ms out of step makes `xstack` emit extra frames.
  So whatever follows a boundary is entered at its second frame, 1 ms
  early. A clip therefore gives up its first frame in the preview, and
  its last (a proxy can come out a frame short, and an entry running
  past its file would pull everything after it earlier).

Also:

- Draw the active-tile highlight and the labels in ImGui over the video.
  Don't change `lavfi-complex` at runtime.
- `lavfi-complex` needs CPU frames, so `hwdec=no`.
- One seek in flight at a time; the newest target wins.
- A hidden window (smoke runs) must never swap buffers: on Wayland the
  swap blocks for good, and so does every fork after it (the child waits
  in the kernel on the inherited DRM fd).
- Still to measure: decode load with 4-6 tiles on hour-long proxies.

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
- **Editing:** every operation in `edit.h`: cuts refused without a
  picture, neighbours merged, moves stopped at neighbours and at the end
  of coverage, a live pass replacing what it played over, undo/redo.
- **Preview:** the EDL as text; and clips whose picture encodes the frame
  number (a bar at x = 3N), proxied, rendered through the EDL + stack
  with `mpv --o`, every tile checked on each of 100 output frames. A flat
  grey level per frame does not survive a CRF 23 proxy; position does.
- **Export (to add):** from a cut list, export, then compare frames at and
  around each cut with the originals at the mapped times. Pictures, not
  counts.

## Milestones

1. ~~Import, probe, device grouping, sync, project JSON, tests~~ done
2. ~~Proxies, grid preview (EDL + lavfi-complex), the app window~~ done
3. ~~Live switching, cut track, tweaking, undo/redo~~ done
4. Export (smart-render main camera, re-encode others, join, master audio)
5. Import and open from the UI (file dialogs), packaging

## Shoot-day notes (for the user, not the code)

- Same frame rate on all cameras (25p)
- Clap where every camera can see it at the start and after breaks
- Keep cameras rolling
- Get parents' original files, not WhatsApp copies
- One folder per camera when copying files off the cards
