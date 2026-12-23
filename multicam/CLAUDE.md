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

All five milestones are done: import, sync, project file, proxies, the
grid preview, live switching, cut editing with undo, and export. The
whole loop works, from the start window or the command line, and it
installs alongside the trimmer (binary, `packaging/multicam.desktop`,
icons).

```sh
multicam                                 # start window: new or open
multicam import play.multicam.json rec/take.wav camA/*.MP4 phone=clip.mov
multicam add play.multicam.json phone2/*.MOV   # recordings that came later
multicam match play.multicam.json phone camA   # phone's colour toward camA's
multicam show play.multicam.json
multicam proxies play.multicam.json      # optional; the editor does it too
multicam play.multicam.json              # the editor
multicam export play.multicam.json out.mp4
multicam play.multicam.json --smoke out.ppm ["KEYS"]
```

`--smoke` is the UI's self-test: the window stays hidden and the last
frame drawn is written as a PPM. Without KEYS it plays three seconds.
With KEYS it runs a script: a number waits that many milliseconds,
`click@X,Y` clicks, `rclick@X,Y` right-clicks, `close` asks the window
to close, anything else is a key (`space`, `2`, `comma`,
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
- `export.{h,cpp}`: the plan (`plan_pieces`) and the render.
- `session.{h,cpp}`: one editing session, without a window: the
  project, undo and redo, the live pass, the export marks, dirty, save
  and autosave, and what each key does to the edit (returned as a
  `Note` for the status line). No ImGui, no mpv, so it is unit-tested.
- `app.{h,cpp}`: the editor window (uses `ui/`): drawing, playback,
  dialogs and background jobs. It holds `const Project &project =
  session.project()`, so anything that changes the edit has to go
  through the session; the compiler refuses the rest. A new action
  that changes the project gets a `Session` method and a test, not a
  lambda in the frame loop.
- `launcher.cpp`: the start window. New project: pick the recordings,
  pick where the project goes, import and sync with progress
  (`create_project`, the same call the CLI makes). Devices come from the
  folders; naming them by hand (`DEVICE=FILE`) is CLI only. Its dialogs
  can't be scripted, so only its first frame is checked
  (`multicam --smoke out.ppm`).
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
   **Layout: output left, cameras right**, always both (the user's
   call; don't make it a toggle). The output is the camera on air alone,
   as the export will show it. It is the same grid picture cropped to
   one tile (`ImGui::Image` with UVs), so it cuts on the exact frame and
   costs no second player; its sharpness is the preview copies' tile
   size, not the originals'.
4. **Tweak**, on the cut track, never on time. "The cut" is the one that
   starts the segment under the playhead:
   - Add a cut: a number while paused changes the angle from the playhead
     to the next cut
   - Change an angle: Shift+number changes the whole segment
   - Move the cut: drag it on the track, or `,` / `.` for one frame
     (Shift: ten)
   - Remove the cut: Delete; the segment joins the previous one
   - Right click a segment on the track: a menu to use another camera
     for it (cameras with no picture at its start are greyed out) or
     to remove its cut. Left click only moves the playhead.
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
5. **Export** (Ctrl+E, or `multicam export`): a save dialog, then a
   progress window with Cancel. `.mp4`, `.mkv` or `.mov`.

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
  at frame 0, each naming a device. Segments are implied. **A cut stays
  until the user removes it** (their call): two neighbours may name the
  same angle, e.g. after a segment was swapped to its neighbour's
  camera, so the place can be given another camera later. Nothing in
  `edit.h` merges; only Delete and a live pass over a cut take it away.
  The export runs through such cuts (`plan_pieces`), so they cost no
  re-encode.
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
   sub-sample interpolation. A Theil-Sen line through the lags of the
   windows that agree gives offset and clock rate together. If that
   line leaves the search range somewhere along the clip (clocks more
   than a few hundred ppm apart on a long recording), the windows are
   searched once more along the line.

- Windows are short on purpose: a 50 ppm clock difference smears a 30 s
  window's peak by 12 samples.
- **Rate** is fitted only when six or more agreeing windows span a minute or
  more, and only kept if it comes out within 500 ppm: clocks differ by
  tens of ppm, so more than that is a bad fit, not a clock. Otherwise
  rate 1.
- The first 10 ms of a file never counts as an onset (a rise from
  nothing would give every file one, and those line up).
- **Confidence** is agreement between windows, not how sharp each one's
  peak is: the largest set of windows whose lags lie within 10 ms of
  one line (`consensus`), scored as -log10 of the chance that unrelated
  audio would agree that well. 3 (`audiosync::MIN_CONFIDENCE`) is one
  in a thousand; below it the source is flagged and keeps its coarse
  offset. Only the agreeing windows go into the offset and rate fit.
  - Why: the first real shoot (a school hall, camera microphones) had
    every correct match at a peak / next-best ratio of 1.0 to 2.7,
    because the reflections are nearly as tall as the direct sound. The
    old ratio threshold flagged all ten clips; with agreement, nine
    score 15 to 99 and their offsets match an independent check to a
    few ms.
  - A clip too short for three windows cannot show agreement and is
    judged by the old ratio, so in a hall it stays flagged.
  - The coarse peak is not a confidence: two unrelated recordings that
    both start with a click line up on it.
- **Short clips are placed by the device's clock** (`place_by_clock`).
  A clip of a few seconds has too little sound to be found in a whole
  event; some chance match always scores higher (a 6.7 s phone clip
  landed 400 s out). The probe keeps each file's `creation_time`
  (`created`; the start of the recording on Sony cameras and iPhones,
  whole seconds). A clip the sound could not place is expected where a
  confident clip of the same device and the difference of their
  recording times put it, and is then matched by sound within 3 s of
  there (`align_near`). It is marked `by_clock` and stays flagged,
  since the sound alone does not prove it. Clocks of different devices
  are never compared.
- **Known limitation:** sound travels about 3 ms per metre, so a phone at
  the back of the hall reads 1-2 frames late. The manual nudge covers it.
- The main camera's second and later clips snap to the frame grid
  independently, costing up to half a frame of sync each.
- If no single source covers the whole event, chaining offsets through
  overlapping clips is v2.

## Looks: colour correction and turned clips

`look.{h,cpp}`. Cameras at one event rarely agree on colour (the first
real shoot: two Sonys strongly yellow under hall lighting, iPhones near
neutral in HLG). A **look** per device brings them together; a **turn**
per clip fixes a recording whose orientation tag is wrong (a phone held
landscape that tagged itself portrait).

- **Data, not files.** `"looks": {device: {warmth, tint, brightness,
  contrast, saturation}}` and `"turn": 0..3` on a source, both in the
  project file and both left out when neutral. Corrected copies of the
  footage are never written.
- **One filter, two places.** `look_filter()` is the only place a look
  becomes pixels: gains per channel (warmth, tint; normalised so grey
  keeps its luma), saturation as a mix with luma, both in one
  `colorchannelmixer`, then contrast and brightness in `lutrgb`, all in
  RGB with the BT.709 matrix spelled out both ways (left to itself the
  conversion assumes BT.601 for untagged video). The preview runs it
  per tile inside the `lavfi-complex` graph at 8 bits; the export runs
  the same chain at 16. `apply_look()` is the same arithmetic on one
  pixel, and a test holds ffmpeg to it.
- **A look needs no new proxies**: changing one sets the graph again
  (at most every 150 ms while a slider moves) and redraws the frame.
  The output view is cut from the same texture, so it shows the look
  too. A turn does need its clip's proxy made again.
- **Proxies are the picture before the look**: turned, and HDR brought
  down to SDR with the export's own `tonemap_filter` when the output is
  SDR. Before this they held the HLG picture as it was, which is not
  what the export produces, and a look cannot be judged on that.
- **Match** (`match_devices`, `match_look`): frames of both devices'
  proxies at up to 16 moments both were recording (the sync says which)
  are reduced to means and covariances; the look whose gains,
  saturation, contrast and brightness carry one set of statistics onto
  the other is solved for in a few rounds. Exact when one camera is the
  other seen through a look and nothing clips (tested); a starting
  point in practice, since the cameras frame the scene differently.
  Padding and crushed black are left out of the statistics.
- **The main camera pays for a look.** Corrected or turned, its pieces
  are encoded instead of copied (`copyable` is false): slower, and no
  longer bit-exact. The Look panel says so when it applies. Other
  angles are encoded anyway, so their looks cost nothing.
- Undo covers looks and turns (one step per slider drag).
- This is correction, not grading: no curves, masks, LUTs or per-clip
  looks. If cameras need more than five numbers to sit together, that
  is a job for a grading tool after the export.
- CLI: `multicam match PROJECT DEVICE TARGET`.

## Adding recordings later

`multicam add PROJECT FILES` (`add_sources`) syncs more recordings into
a project that is already being edited: footage from another phone that
arrives the next day. The new files are aligned against the project's
sync reference and placed on the timeline as it stands (the reference's
offset, rate and nudge taken into account). Nothing already there
moves: sources, nudges, cuts, programme length. Files the project
already has are skipped, so the whole folder can be given again. A new
device becomes a new tile. Short clips use the device's clock as in the
first sync, with the project's existing clips of that device as anchors.

From the command line, run it with the editor closed (the editor reads
the project once, and its grid is fixed for the session). In the editor
it is "Add recordings..." in Sync & settings: files are picked, synced
on a background job against a copy of the project as it stands (unsaved
edits included), the result is saved, and `run_app` returns `REOPEN` so
that `main` opens the editor on it again; a fresh session is the simple
way to a grid with another camera in it and preview copies for the new
clips. Undo history does not survive that. A scripted run takes the
files from `MULTICAM_SMOKE_ADD`. The button pauses first and the job
waits for the live pass to be written into the cuts, or switches made
during playback would be missing from the copy and lost on reopen; it
is disabled while a dialog or another job is up.

## Who is the main camera, and whose sound

`import_sources` guesses: the main camera is the video device with the
most footage, unless that one is upright and a landscape device has at
least half as much (`guess_main_device`: a phone left running all
evening must not beat the camera); the master audio is the longest
sound-only file, else the longest file with sound. Guesses, so they
are shown before anything is lined up: the start window lists what was
found with both as choices, and `multicam import` takes `--main DEVICE`
and `--audio ID`. `choose_roles` applies a choice; it is only valid
before syncing (offsets are relative to the reference, and the output's
frame rate decides every cut's frame number), so there is no changing
either in a project that exists. Files that all lie in one folder are
each a camera of their own; otherwise the folder is the camera.

## What the editor does when things go wrong

- A project that will not load, or a recording that is missing at start:
  a window says so (`show_error`), since stderr goes nowhere on a
  desktop.
- A recording that goes missing mid-session (a drive unplugged), a
  failed or cancelled preview build, or mpv refusing what it was given
  (`MpvView::take_error`): the status line says why, the session and its
  cuts stay, and "Try the preview again" appears.
- Closing the window during an export asks first; it used to cancel the
  export silently.
- Background work (preview build, export, adding recordings, creating
  a project) runs in a `background::Job` (`core/job.h`, drawn by
  `ui::draw_job`). Its future is its last member so that it is
  destroyed, and its worker waited for, before the state the worker
  uses; work that gives up after `cancel` was set ends as "cancelled"
  however it words its own failure. The trimmer still has its own
  hand-written jobs (#44).

## Autosave

A long edit must not hang on remembering Ctrl+S. While there are unsaved
changes the editor writes the project to `PROJECT.multicam.json.autosave`
every 20 s (only when it differs from the last one written), and removes
it on a save, on a deliberate discard, and when the changes are undone
by hand. One that is still there at start, and newer than the project,
is from a session that did not end properly: it is loaded in place of
the project, the session starts with unsaved changes, and the status
line says so. The project file itself is only ever written by a save.
Scripted runs (`--smoke`) neither write nor read it unless
`MULTICAM_SMOKE_AUTOSAVE` is set, so one test's edits never turn up in
the next. A failed write (full disk) is reported and the session goes on.

## Proxies

Built when the editor opens the project (not at import), cached in
`proxies/` next to the project. Preview only, never exported.

Cache keys (`file_key`) are the file's path **relative to the project**
and its size, plus tile size, frame rate and clock rate. Not the
absolute path and not the mtime: a project folder that is moved, or
copied to another machine, keeps its preview copies and rendered parts.
The encoder settings are not in the proxy key; change `proxy.cpp`'s
encode line and old proxies must be deleted by hand.

**Every preview copy carries the same colour tags** (BT.709, limited
range; `TAGS`, a `setparams` filter, because the encoder takes them
from the frames and ignores `-color_trc` and friends as output
options), the black filler included. Where a tile's EDL goes from a
file with one set of tags to a file with another, mpv rebuilds its
filter graph, and an exact seek that lands on the last frame before
that never completes: `seeking` stays true, and since the editor sends
one seek at a time the transport is dead from then on. Camera files
tagged BT.709 after untagged filler did exactly that one frame before
each clip began (found when the screenshot script hung on real
footage; generated test clips are untagged like the filler, which is
why no test had met it). The key ends in `|709`; a copy under the
older name is retagged in place of an encode (`retag`: stream copy
with `h264_metadata`, a second for a 35 minute clip) and removed.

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

The output view is the grid's own picture cropped to the tile on air
(see the workflow above), not a second player.

## Export

`plan_pieces` turns the cut list into pieces: each segment, split where
its angle's clips begin and end, so a piece is one clip or black. They
tile the programme exactly. Then, per piece:

- **Main camera:** `core/`'s smart render (`plan_segment` +
  `render_part`): stream copy between keyframes, re-encode only the
  edges. A clip is only copied when it already is what the output is:
  the reference clip's codec, pixel format and size, the project's
  frame rate, constant frame rate, no rotation, seekable to the frame,
  closed GOPs, no look and no turn. Otherwise it is re-encoded like any
  other angle. **Open GOPs are the common case, not the exception**:
  the first real shoot's Sony XAVC S files are open-GOP H.264, so none
  of the main camera was copied (35 minutes: 12 minutes of rendering,
  9 Mbit/s out of the camera's 49 at the default quality).
  `main_copy_blocker` gives the reason and the export window shows it.
- **Stretches:** re-encoded pieces are rendered `RENDER_CHUNK` (750)
  programme frames at a time, on fixed frames of the programme, each a
  cached part. Moving a cut renders again only the stretches that touch
  it; everything else is found in `proxies/render`. A part's file time
  is touched when it is used, and after a whole export the parts it did
  not use and that are a day old are removed.
- **Scans are kept**: the open-GOP flag and the keyframe list of a
  main-camera clip are stored beside the parts (`.gop`, `.keys`, keyed
  by path, size and time of writing). The open-GOP check reads 12 s and
  is asked first; the keyframe scan reads the whole file and is only
  needed for a clip that will be copied.
- **A range:** `export_programme(..., first, last)` renders frames
  [first, last) only, audio trimmed to match. In the editor `I` and `O`
  mark it (not saved), the export window offers it, and
  `multicam export PROJECT OUT FROM TO` takes seconds. It shares the
  cached parts with whole exports where the stretches coincide.
- **Quality:** `output.crf` in the project (0 or absent: 18), set in
  the export window (15 and 12 offered). It replaces the CRF in
  `encode_args`; the VBV cap at 1.5 times the source's bitrate stays.
- **Other angles:** re-encoded with `core/`'s matched parameters
  (`encode_args` from the main camera's longest clip), forced to the
  output rate, scaled and padded to the output size. Seeks to the mapped
  start and runs at the clip's clock rate from there (`setpts=PTS/rate`,
  as in the proxies): a piece can be half an hour long, and 50 ppm over
  that is two frames. If the clip runs out early its last frame is held, so a part is
  never short.
  **Which source frame:** the one nearest in time to the output
  frame's. The seek goes a fifth of a second early and the `fps`
  filter is told where output frame 0 lies (`start_time`); without
  that it starts counting at whatever frame the seek yields first, and
  a part from a clip off the output's grid (every phone) could play one
  frame early throughout. Found by the phone-style export test, not by
  eye: 40 ms does not show in a side by side. The lead has to cover one
  of the *clip's* frames, not one of the output's: with half an output
  frame, a 25 fps angle in a 50 fps programme repeated a frame at every
  join of two rendered stretches (found in review; the slower-angle
  test holds it).
- **Clip edges:** `clip_frames` (project.cpp) is the one answer to
  which programme frames a clip has a picture for; `coverage`,
  `covered_ranges`, `plan_pieces` and the preview layout all use it.
  The preview still gives up a frame at each end of a clip (see
  `edl_text`), so it can show black where the export has a picture,
  never the reverse.
- **No picture:** black.
- **HDR into SDR:** a PQ or HLG clip in an SDR programme is tone mapped
  (`tonemap_filter`: zscale to linear BT.709, hable, highlights
  desaturating as they near white). Checked on real iPhone HLG clips
  and on a synthetic grey ramp, which stays exactly neutral. The gamut
  conversion makes coloured light more saturated than the raw HLG
  signal looks when shown unconverted; that is correct, not a cast.
  SDR into an HDR programme is refused.

Every part is a video-only MPEG-TS file of an exact frame count
(`-frames:v`), and they are joined with the `concat:` protocol. That
protocol opens every file at once and takes them in one argument, so
past 200 parts (`join_limit`) they are first laid end to end in one
file, which is byte for byte what the protocol would read; 1,000 parts
hit the common 1,024 open-file limit and 2,500 the 128 KiB argument
limit, both only after all the rendering. Three
things about that join, all found by testing (the first two are findings
12 and 13 in `core/CLAUDE.md`, which bit the trimmer as well):

0. **Every part carries the same decode lead** (`uniform_lead_args`, on
   the cached re-encodes here and inside `render_part` for the copies).
   Without it a main camera whose B-frame delay differs from libx264's
   gets two frames on one timestamp at each join.

1. **Short parts vanish without `-dts_delta_threshold`.** Each part's
   timestamps start afresh and ffmpeg chains them by noticing the jump
   back, but by default only a jump of more than 0.1 s counts. A part of
   three frames or fewer at 25 fps was laid over its neighbour and the
   output came up frames short. The join sets the threshold to 5 ms,
   which is safe here because every part is constant frame rate and
   video only, and it places even a one-frame piece exactly. (The
   trimmer's parts carry audio, so it stamps alternate parts 100 s apart
   instead and keeps a small residue.)
2. **The picture must be put back at zero.** That chaining goes by decode
   time, so the first picture lands a reorder delay (two frames) after
   zero while the audio starts at zero. `-bsf:v setts` shifts the video
   by its first packet's time.

Master audio comes from the original file through
`programme_audio_filter` (shared with the preview: rate, offset, padded
or trimmed to the programme) and is encoded as AAC 256k over the joined
video.

Re-encoded parts are cached in `<project dir>/proxies/render`, named by
a hash of source identity, start, length, filter and encoder settings,
so after a tweak only the changed pieces render again. Stream copies are
not cached (they are fast, and as large as what they copy); they go in a
hidden folder next to the output that is removed afterwards. The output
is written under a hidden `.part` name and renamed when complete.
Progress counts output frames and Cancel stops the ffmpeg in flight.

The result stays trimmer-friendly: constant frame rate, closed GOP
(explicit for x265), never MPEG-TS.

Not done: the cache is never pruned (delete `proxies/render` to reclaim
it); a killed export leaves its hidden temp folder behind.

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
- **Session:** what the keys do and say (cut, whole segment, move,
  remove), a drag as one undo step, undo reporting when the preview must
  be laid out again, a live pass landing as one step when playback
  stops, marks keeping in before out, save, and the autosave's whole
  life: written when due and changed, picked up when newer than the
  project, ignored when older, unreadable or not asked for, removed on
  save and on discard, and a failure to write reported without ending
  the session.
- **Editing:** every operation in `edit.h`: cuts refused without a
  picture, cuts kept between segments on one angle, moves stopped at neighbours and at the end
  of coverage, a live pass replacing what it played over, undo/redo.
- **Preview:** the EDL as text; and clips whose picture encodes the frame
  number (a bar at x = 3N), proxied, rendered through the EDL + stack
  with `mpv --o`, every tile checked on each of 100 output frames. A flat
  grey level per frame does not survive a CRF 23 proxy; position does.
- **Export:** `plan_pieces` as pure logic; then the same bar-coded clips
  (now with keyframes every 10 frames, the main camera without B-frames
  and the others with, so copies meet re-encoded edges of a different
  reorder delay), cut nine ways including into a gap and into pieces of
  one and two frames, exported to mp4 and again to mkv after moving a
  cut. Every one of the 100 frames must show the right frame of
  the right angle or black; presentation times must be exactly one frame
  apart starting at zero with the audio; the decode must be silent; the
  second export must reuse the cache; refused exports must leave nothing.
  Not covered: audio placement (the filter is shared with the preview,
  which doesn't check it either), HDR, rotated or VFR main cameras.

## Milestones

1. ~~Import, probe, device grouping, sync, project JSON, tests~~ done
2. ~~Proxies, grid preview (EDL + lavfi-complex), the app window~~ done
3. ~~Live switching, cut track, tweaking, undo/redo~~ done
4. ~~Export (smart-render main camera, re-encode others, join, master
   audio)~~ done
5. ~~New and open from the UI, packaging~~ done

## Shoot-day notes (for the user, not the code)

- Same frame rate on all cameras (25p)
- Clap where every camera can see it at the start and after breaks
- Keep cameras rolling
- Get parents' original files, not WhatsApp copies
- One folder per camera when copying files off the cards
