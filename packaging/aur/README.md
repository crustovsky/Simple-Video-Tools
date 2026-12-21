# AUR packaging

Canonical copy of the AUR `PKGBUILD` (package `simple-video-tools`,
which installs both tools). The AUR is a separate git remote, cloned
next to this repository as `../aur-simple-video-tools`.

Nothing is on the AUR yet. The first push creates the package:

```sh
git clone ssh://aur@aur.archlinux.org/simple-video-tools.git ../aur-simple-video-tools
```

`tools/mkpkg.sh` builds the package from this checkout's last commit,
without a tag. CI does that on every pull request (job `packages`).

On each release, after `tools/release.sh --checksum X.Y.Z` is merged:

```sh
cp packaging/aur/PKGBUILD ../aur-simple-video-tools/
cd ../aur-simple-video-tools
makepkg -f                      # from the tag tarball this time: the
                                # only build that checks the pinned sums
makepkg --printsrcinfo > .SRCINFO
git add PKGBUILD .SRCINFO
git commit -m "Update to X.Y.Z"
git push
```

Between a release's version bump and its checksum step the first entry
of `sha256sums` reads `PIN_AFTER_TAG`: a recipe copied to the AUR too
early fails loudly instead of building the wrong tarball.
