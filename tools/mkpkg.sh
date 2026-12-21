#!/bin/sh
# Builds the pacman package from this checkout's last commit (uncommitted
# changes are not in it) rather than from a release tarball, so it works
# before a tag exists. The result lands in
# packaging/aur as <pkgname>-<version>-<rel>-<arch>.pkg.tar.zst. The
# libraries the build bundles (imgui and the rest of source=()) are still
# downloaded, once, next to the PKGBUILD.
set -eu
cd "$(dirname "$0")/.."
name=$(sed -n 's/^pkgname=//p' packaging/aur/PKGBUILD)
ver=$(sed -n 's/^pkgver=//p' packaging/aur/PKGBUILD)
# Under the names the PKGBUILD expects of the tag tarball: the file, and
# the folder GitHub gives it (the repository's name, not the package's).
git archive --format=tar.gz --prefix="Simple-Video-Tools-$ver/" -o "packaging/aur/$name-$ver.tar.gz" HEAD
cd packaging/aur
makepkg --noconfirm --skipchecksums --force --cleanbuild "$@"
# makepkg's work folders hold a copy of the tree, CLAUDE.md included, which a
# coding session would load as the rules of whatever was packaged last.
rm -rf src pkg
