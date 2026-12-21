# CLAUDE.md

## What this is

Simple Video Tools: a small suite of native Linux video tools. Each tool
does one job well and they chain through plain files.

- `trimmer/`: Simple Lossless Video Trimmer. Cut one long recording on a
  single-track timeline, export losslessly where possible. Released.
- `multicam/`: Simple Multicam Editor. Sync several recordings of one
  event, switch between angles, export one full-length edit. In progress.
- `core/`: what the tools share without a UI. Binary lookup,
  subprocesses, probe, the smart-render export.
- `ui/`: the window (GLFW + ImGui, fractional scaling) and the mpv video
  view. multicam uses it; the trimmer still has its own copy of the same
  code in `trimmer/main.cpp` and should move over in a hand-tested change.

Pipeline: `multicam -> full-length edit -> trimmer (optional) -> final`.

None of this is a video editor. No transitions, compositing, effects,
titles or grading. If a request drifts toward "a small Kdenlive", it's out
of scope.

Each directory has its own CLAUDE.md. Read the one for the code you touch:
`core/CLAUDE.md` holds the export pipeline findings (read it before
changing any ffmpeg invocation), `trimmer/CLAUDE.md` and
`multicam/CLAUDE.md` hold each tool's workflow, formats and status.

## Stack

- **C++20**, CMake + Ninja. Linux only.
- **Dear ImGui** on **GLFW** + OpenGL 3.3 core, GL loading via libepoxy.
- **libmpv render API** (`mpv/render_gl.h`) for preview: mpv renders into
  an FBO shown as an ImGui image.
- **ffmpeg/ffprobe via subprocess** (fork/exec + pipes). No ffmpeg linking,
  no wrapper libraries.
- nativefiledialog-extended (portal-backed dialogs), nlohmann/json, Catch2.
  All pinned and fetched with FetchContent.

No other dependencies without a clear case. Ask before adding one.

## Layout and build

```sh
cmake -B build -G Ninja && cmake --build build
ctest --test-dir build
```

Targets: `svt_core` (core/), `svt_ui` (ui/), `trimmer_core` + `trimmer`,
`multicam_core` + `multicam`. Tests live in `tests/`: `trimmer_tests`, `multicam_tests`, and
`export_e2e` (`tests/e2e.sh` + `tests/e2e_export.cpp`).

Code moves into `core/` only when a second tool actually needs it. Keep
every test green when it does.

## Conventions

- Simplicity and readability over cleverness. Keep it flat; no premature
  abstraction, no speculative config.
- Functions short and named for what they do. Fail loudly with clear
  messages, especially around ffmpeg errors.
- ImGui idiom: state lives in plain structs, drawn every frame. Don't cache
  until a profiler says so.
- Long work (load scans, sync, export) runs on a worker thread behind a
  cancellable progress modal, and cancel kills the ffmpeg child in flight.
- All external binaries resolve through `paths::binary_path`.
- Positions the user edits are frame numbers, never float timestamps.
- Project files are plain JSON next to the media, with a `version` field,
  relative paths, written via temp file + rename.
- **Verify content, not counts.** Exports have shipped with exactly the
  right number of frames and the wrong frames. Tests compare pictures.
- GPL-3.0-or-later.

## Packaging and releases

- `packaging/PKGBUILD` is the Arch package: dynamic linking against system
  ffmpeg/libmpv, FetchContent deps listed in `source=()` with checksums,
  built with the network unshared. Its first checksum reads
  `PIN_AFTER_TAG` between releases, so an unpinned recipe fails loudly.
  The AUR clone lives in
  `../aur-simple-lossless-video-trimmer`; the maintainer pushes it (the key
  has a passphrase).
- `.github/workflows/ci.yml` builds and tests in an Arch container
  (current ffmpeg). There is no CI on an older toolchain: the first place
  Ubuntu's compiler sees the code is `release.yml`.
- `release.yml` (v* tags, or workflow_dispatch for an artifact only) ships
  a static tarball: `packaging/build-static-deps.sh` builds pinned static
  glfw/epoxy/ffmpeg libs/libass/libplacebo/libmpv,
  `-DTRIMMER_STATIC_DEPS=ON` links them, and checksummed BtbN static
  ffmpeg/ffprobe sit next to the binary.
- Per release: bump the version in CMakeLists.txt, tag, wait for
  release.yml, pin the tag tarball's sha256 in the PKGBUILD, `makepkg -f` +
  namcap in a scratch dir, copy the PKGBUILD to the AUR clone,
  `makepkg --printsrcinfo > .SRCINFO`, commit there.
- One package, both tools: `cmake --install` and the PKGBUILD ship
  `trimmer` and `multicam`, each with its `.desktop` entry and icons.
  The AUR package keeps the name `simple-lossless-video-trimmer`. The
  static release tarball still carries the trimmer only.
- The repo was renamed to Simple-Video-Tools after v0.2.1. GitHub names
  a tag tarball's top folder after the repo's current name, so the same
  tag now downloads with a different folder and a different sha256: the
  AUR recipe published for 0.2.1 fails its checksum until the next
  release (or a pkgrel bump with the new sum and folder) replaces it.
- No Windows or macOS port. A partial Windows port of the subprocess/paths
  layer is parked on the `windows-port` branch, well behind main.

## Gotchas

- `vo=libmpv` must be set explicitly, or mpv opens its own window.
- Free the mpv render context before destroying the mpv handle.
- Scrubbing uses keyframe seeks while dragging and one exact seek on
  release. A global `hr-seek=yes` can't scrub in real time.
- File dialogs run between frames with playback paused, never inside
  NewFrame/Render. If NFD init fails, disable dialogs and skip `NFD_Quit`.
- GLFW/libdecor pulls GTK in-process on Wayland, so launching with a
  broken PATH crashes in gdk-pixbuf before the app starts. That's the
  desktop, not the app.
- mpv's `dmabuf-wayland` VO refuses valid 10-bit HDR output. Check exports
  with `ffmpeg -v error -i FILE -f null -` or `mpv --vo=gpu-next FILE`.
