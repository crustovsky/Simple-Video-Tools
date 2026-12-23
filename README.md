# Simple Video Tools

Two small native Linux video tools. Each does one job.

- **Simple Lossless Video Trimmer** (`trimmer`): load a long recording,
  cut it on a single-track timeline, export without re-encoding wherever
  that is possible.
- **Simple Multicam Editor** (`multicam`): line up several recordings of
  one event by their sound, switch between cameras while it plays, tidy
  the cuts, export one full-length edit from the original files.

They chain: `multicam` makes the edit, `trimmer` cuts it down if needed.

[Screenshots](#screenshots) · [Install](#install) · [Trimmer](#trimmer) ·
[Multicam](#multicam) ·
[Building](#building-from-source) · [Status](#status-and-limits) ·
[License](#license)

## Screenshots

| | |
|---|---|
| ![Trimmer](docs/screenshots/trimmer.png)<br>**Trimmer**: a 43-minute recording, four kept segments over the waveform | ![Multicam editor](docs/screenshots/multicam.png)<br>**Multicam**: three cameras in sync, the one on air framed, the cut track below |
| ![Multicam sync and settings](docs/screenshots/multicam-sync.png)<br>**Multicam**, sync and settings (`F2`): how well each recording matched, its clock drift, a nudge in frames, a quarter turn, and adding recordings later | ![Multicam look](docs/screenshots/multicam-look.png)<br>**Multicam**, look: a colour correction per camera, here the close camera matched to the wide one |
| ![Multicam export](docs/screenshots/multicam-export.png)<br>**Multicam**, export: the whole programme or the range marked with `I` and `O`, and the quality | |

## Install

Each [release](https://github.com/crustovsky/Simple-Video-Tools/releases)
carries:

- a pacman package for Arch, with both tools:
  `pacman -U simple-video-tools-*.pkg.tar.zst`. It is not in the AUR
  yet; until it is, `tools/mkpkg.sh` in a checkout builds the same
  package.
- a self-contained `linux-x86_64` tarball: both tools with
  glfw/epoxy/libmpv linked statically and static `ffmpeg`/`ffprobe`
  beside them. It needs only desktop-base libraries (glibc 2.39 or
  newer, GL, fontconfig/freetype, alsa, dbus). Unpack and run.

`SHA256SUMS` on the release lists both: with it beside what you
downloaded, `sha256sum -c --ignore-missing SHA256SUMS` says whether the
file arrived whole.

Anywhere else, [build it from source](#building-from-source).

Both tools run `ffmpeg` and `ffprobe` as programs (found on `PATH`, next
to the binary, or through `SVT_FFMPEG` / `SVT_FFPROBE`), and
open their file dialogs through `xdg-desktop-portal`.

## Trimmer

1. Open a recording. The timeline starts as one segment.
2. Scrub, and cut at the playhead (`S`). A cut only splits; nothing is
   discarded yet.
3. Trim a segment by dragging its edges or with `I` / `O`, to the frame.
   What you trim away becomes a gap, and gaps are what gets left out.
4. Export merged into one file (`Ctrl+E`) or one file per segment
   (`Ctrl+Shift+E`).

The export copies the stream between keyframes and re-encodes only the
few frames from each cut to the nearest keyframe, so an hour-long
recording exports in seconds and loses nothing in the copied parts.
The edit is saved next to the recording as `recording.mp4.json`; the
recording itself is never touched.

Also there: waveform on the timeline, keyframe ticks, zoom to the frame,
a skip-gaps preview of the result (`G`), undo and redo, a cancellable
load and export.

| Key | Does |
|---|---|
| Space, J / K / L | play or pause, shuttle back / stop / forward |
| Left / Right | one frame (Shift: one second) |
| S | cut at the playhead |
| I / O | set in / out of the selected segment |
| Del / Shift+Del | delete the segment / undo its cuts |
| G | preview with the gaps skipped |
| Scroll, + / -, `\` | zoom, zoom to fit |
| Ctrl+Z / Ctrl+Shift+Z | undo / redo |
| Ctrl+O / Ctrl+S | open / save |
| Ctrl+E / Ctrl+Shift+E | export merged / separate |

**Sources:** H.264, HEVC or MPEG-1/2 video with AAC, AC-3, E-AC-3, MP3
or MP2 audio, in mp4, mov or mkv. Constant frame rate is assumed (a
variable-rate file loads with a warning). Exports carry the first video
stream and the audio; subtitle and data tracks are left out, and the app
says so at load. Open-GOP sources and MPEG-1/2 video re-encode each kept
segment whole instead of copying its middle.

MPEG-TS and MPEG-PS recordings (`.ts`, `.m2ts`, `.mpg`) are refused:
ffmpeg cannot seek them to the frame. Remux first, which is lossless and
takes seconds: `ffmpeg -i in.ts -c copy out.mkv`.

## Multicam

1. **New project** (start `multicam` with no arguments): pick every
   recording of the event, each camera's and phone's clips and the
   separate audio recording if there is one. Keep each camera's clips in
   a folder of their own; the folder is the camera.
2. They are lined up by their sound, to within a millisecond, including
   the slow drift between two devices' clocks over a long take. Before
   that, the window shows which camera it took for the main one and
   which recording for the sound, and either can be changed.
3. Play. Every camera runs in a grid on the right, in sync. Press `1` to `9` (or
   click a picture) to switch, like a vision mixer. The switches are
   written to the cut track when you stop.
4. The left half of the window is the output: only the chosen camera,
   cutting where your cuts are, as the export will show it. The right
   half is every camera.
5. Tidy up: move a cut by a frame with `,` and `.`, and it replays so
   you can judge it. Change an angle, delete a cut, undo.
6. **Export** (`Ctrl+E`). The main camera's footage is copied where it
   can be, the other cameras are re-encoded to match it, and the result
   is one file the length of the event. Many cameras record in a way
   that cannot be cut and joined losslessly (open GOPs); then the main
   camera is encoded too, and the export window says so. What was
   rendered is kept, so exporting again after moving a cut is quick.
   To look at one stretch without rendering everything, mark it with
   `I` and `O` and export the marked range. The window also has a
   quality setting.

A camera that stopped recording, or a phone clip that covers only one
song, simply has no picture for the rest: you can't cut to it there, and
the track shows where.

When a match is weak (a camera far from the sound, a clip with no
audio), "Sync & settings" (`F2`) shows it, and a recording can be nudged
by frames against the others. A clip that plays sideways or upside down
(a phone that misread how it was held) is turned there too.

Cameras rarely agree on colour. "Look" gives each camera a correction:
warmth, tint, brightness, contrast and saturation, with "Match to" to
set a starting point from another camera at moments both were
recording. The numbers live in the project file; the recordings are
never rewritten, and the correction is applied in the preview and in
the export. Correcting the main camera means its picture is encoded
anew in the export instead of copied, which the panel points out when
that makes a difference.

Footage that turns up later (another phone, handed over the next day)
goes in with "Add recordings..." in Sync & settings: it is lined up
with the rest by its sound, and nothing you have already done moves.

| Key | Does |
|---|---|
| Space | play or pause |
| 1-9 while playing | switch camera live |
| 1-9 while paused | cut to that camera at the playhead |
| Shift+1-9 | change the camera of the whole segment |
| Up / Down | previous / next cut |
| , / . | move the cut one frame earlier / later (Shift: ten), then replay |
| Enter | replay the cut |
| Delete | remove the cut |
| Right click on the track | use another camera for that segment, or remove its cut |
| Left / Right, Home / End | one frame (Shift: one second), start / end |
| Scroll, + / -, `\` | zoom the track, fit |
| Ctrl+Z / Ctrl+Shift+Z | undo / redo |
| I / O | mark a range to export on its own |
| Ctrl+S / Ctrl+E | save / export |
| F1 / F2 | keys / sync and settings |

Unsaved work is also kept beside the project every 20 seconds
(`.autosave`), and picked up at the next start if the editor did not
close properly.

The project is one `.multicam.json` file next to the recordings; preview
copies and the export's cache live in a `proxies` folder beside it and
can be deleted at any time. The recordings are never touched.

On the day: the same frame rate on every camera, and a clap everyone can
hear at the start and after each break, make the sync certain.

From a shell, for scripting:

```sh
multicam import gig.multicam.json rec/room.wav wide/*.MP4 phone=clip.mov
multicam import gig.multicam.json --main wide --audio room rec/* wide/* phone/*
multicam add gig.multicam.json phone2/*.MOV
multicam export gig.multicam.json gig.mp4
multicam export gig.multicam.json part.mp4 60 90   # only 1:00 to 1:30
```

`match` sets one camera's colour correction from another's (the same
thing as "Match to" in the editor's Look panel).

`add` syncs recordings that arrive later into a project you are already
editing (close the editor first; or use "Add recordings..." in the
editor's Sync & settings, which does the same and reopens the
project). Your cuts and adjustments stay as they are; files the project
already has are skipped.

## Building from source

```sh
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build
./build/trimmer [VIDEO]
./build/multicam [PROJECT.multicam.json]
cmake --install build          # both tools, desktop entries, icons
```

Needs cmake, ninja, git, a C++20 compiler, pkg-config, glfw, libmpv,
libepoxy, fontconfig and dbus (on Arch: `glfw mpv libepoxy fontconfig
dbus`). Dear ImGui,
nlohmann-json, Catch2 and nativefiledialog-extended are fetched at
configure time. At run time: ffmpeg, and xdg-desktop-portal for the file
dialogs.

The tests cut and export real generated clips with the installed ffmpeg
and check every frame: the right picture, and at the right time. They
skip when ffmpeg lacks libx264 or libx265.

`tools/mkpkg.sh` builds the pacman package from a checkout. CLAUDE.md
and the CLAUDE.md in each folder document the design and what the export
pipeline had to learn the hard way.

## Status and limits

- Linux only for now. A Windows build is planned.
- Constant frame rate everywhere. Variable-rate phone footage works as a
  multicam angle (it is re-encoded), not as the trimmer's source or as
  the multicam main camera's copied footage.
- Multicam is new in 0.3.0. Its export is checked frame by frame on
  generated footage (25, 29.97 and 30 fps, rotated, variable rate,
  open GOP), and has been through a real shoot: two cameras and two
  phones over 35 minutes, HDR phone clips tone mapped into an SDR
  programme, every cut on the right frame and the sound on the
  millisecond.
- A project's main camera and sound are chosen when it is made and
  cannot be changed afterwards.
- The multicam screenshots show a staged shoot (`tools/screenshots.sh`):
  three stretches of one recording standing in for three cameras.

## License

The source is MIT (see `LICENSE`).

The release tarball is a different matter: it links libmpv and ffmpeg's
libraries statically and carries `ffmpeg` and `ffprobe`, all in their
GPL builds, so that tarball as a whole is distributed under
GPL-3.0-or-later. It includes the GPL's text, a note saying so, and the
notices of everything linked in (`licenses/`). The pacman package holds
only this project's own binaries and is MIT; the mpv and ffmpeg it uses
are your distribution's.
