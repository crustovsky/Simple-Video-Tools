# AUR packaging

Canonical copy of the AUR `PKGBUILD` (package
`simple-lossless-video-trimmer`, which installs both tools). The AUR is
a separate git remote, cloned next to this repository as
`../aur-simple-lossless-video-trimmer`.

`tools/mkpkg.sh` builds the package from this checkout, without a tag.
CI does that on every pull request (job `packages`).

On each release, after `tools/release.sh --checksum X.Y.Z` is merged:

```sh
cp packaging/aur/PKGBUILD ../aur-simple-lossless-video-trimmer/
cd ../aur-simple-lossless-video-trimmer
makepkg -f                      # from the tag tarball this time
makepkg --printsrcinfo > .SRCINFO
git add PKGBUILD .SRCINFO
git commit -m "Update to X.Y.Z"
git push
```

Between a release's version bump and its checksum step the first entry
of `sha256sums` reads `PIN_AFTER_TAG`: a recipe copied to the AUR too
early fails loudly instead of building the wrong tarball.
