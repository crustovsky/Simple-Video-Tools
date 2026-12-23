# trimmer/CLAUDE.md

**Simple Lossless Video Trimmer.** One job: load a long recording, cut it
on a single-track timeline, export the result losslessly where possible.
No multi-track, ever. Released (v0.2.1 was the last trimmer-only release); the export pipeline it drives is
documented in `core/CLAUDE.md`.

## Workflow

1. Load a recording; the timeline starts as one continuous segment.
2. Razor cuts at the playhead **only split**; nothing is discarded by a cut.
3. Trim a segment by shifting its in/out points, **frame-accurate**, never
   keyframe-snapped. Trimmed-off frames become a gap (the discarded region).
4. Keep/discard is **derived, never toggled manually**.
5. Export: **separate files** (one per segment) or **merged** (concatenated).

## Compatibility contract (do not break)

- **Sidecar**: plain JSON next to the source (`recording.mp4` ->
  `recording.mp4.json`), `version: 1`, `source` relative, `segments` with
  `in`/`out` in frame numbers. Key order is fixed (`ordered_json`), so
  saves are byte-stable. Existing sidecars must keep opening.
- **`.peaks` waveform cache**: magic `SLVTPK01`, little-endian header,
  min/max int8 mono envelope at 50 buckets/s, keyed to source size + mtime.
  It's a cache: stale or corrupt files regenerate silently.

## Modules

- `main.cpp`: window, GL context, mpv, main loop, layout, shortcuts,
  dialogs, load and export workers.
- `model.{h,cpp}`: edit state, segment ops (split/merge/delete,
  set_in/set_out), undo/redo checkpoints, sidecar load/save.
- `timeline.{h,cpp}`: ImDrawList timeline: ruler, segments over gap
  background, keyframe ticks, waveform, playhead, zoom/scrub/drag/select.
- `waveform.{h,cpp}`: peak extraction thread + `.peaks` cache.

## Keys

Space play/pause, J/K/L shuttle (1x -> 2x -> 4x -> 8x; K/Space reset),
arrows frame-step, Shift+arrows 1 s, Home/End, I/O set in/out on the
selected segment, S razor at the playhead, Del delete segment, Shift+Del
cancel segment, Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y undo/redo, G skip-gaps
preview, +/-/scroll zoom, `\` zoom to fit, Ctrl+O/S open/save, Ctrl+E /
Ctrl+Shift+E export merged/separate, F1 shortcut reference.

Keep the set small and conventional (NLE muscle memory). Bare-key shortcuts
ignore Alt/Super chords and are inert during a live timeline gesture.

## Behaviour worth knowing

- **Cut** (`model.split`) acts on the segment under the playhead, so it
  works while playing. **Set In/Out** act on the selected segment and are
  **rejected, not clamped**, outside its valid range. Edge **drags clamp**.
- **Cancel Segment** (`model.merge`) dissolves a segment's boundaries into
  a neighbour and keeps its video. **Delete Segment** turns it into a gap.
- Edge drag: 6 px hit zone, the cursor's side picks the segment at a shared
  boundary, 3 px threshold before any trim, one undo step per drag, the
  playhead parks on the trimmed boundary.
- Seeks are gated on mpv being idle so the newest drag target wins instead
  of queueing behind slow decodes. The playhead holds the seek target until
  mpv lands, with a wall-clock backstop.
- Skip Gaps is reactive: checked per frame against the live model, so
  edits mid-playback apply at once. A frame of gap can flash at a cut.
- Loading swaps in the new state only after a successful scan; unsaved
  edits prompt on open and on close. Sidecars restore by opening the video.
- Export refuses a target equivalent to the source (the render uses `-y`).
- VFR sources load with a warning and a persistent [VFR] indicator.
  Unsupported codecs load and preview, and fail loudly on export.
- `trimmer VIDEO --smoke [OUT.ppm]` runs about 180 frames unpaused and
  prints what mpv reported; with OUT.ppm it also writes the last frame
  drawn, which is how to see that the picture and layout survived a
  change to `ui/`. With `TRIMMER_SMOKE_EXPORT=FILE` in the environment
  it then exports what is loaded (the sidecar's segments, if there is
  one), merged, to FILE, prints how that ended and exits 1 if it
  failed: the one way to drive load, waveform and export through the
  window without a person.

## Tests

`tests/test_model.cpp` locks the segment-op invariants and sidecar
validation; `tests/test_waveform.cpp` the peaks cache. UI is hand-tested
against `TESTING.md` before a release.

## Not done

- Arrows always move the playhead; there is no "focused boundary" mode.
- Reverse shuttle can be choppy depending on the codec.
- Thumbnail filmstrip: deferred. If it ever lands it stays behind a toggle.
