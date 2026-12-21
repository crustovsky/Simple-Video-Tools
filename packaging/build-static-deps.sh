#!/usr/bin/env bash
# Build static libs for the self-contained release binary: glfw, libepoxy,
# ffmpeg (libraries only, for libmpv), libass, libplacebo, libmpv. Installs
# into build/static-deps; configure the app against it with
#
#   PKG_CONFIG_PATH=build/static-deps/lib/pkgconfig \
#     cmake -B build-static -G Ninja -DSVT_STATIC_DEPS=ON
#
# Leaf dependencies stay dynamic on purpose: glibc, GL (loaded at runtime
# by epoxy/glfw), fontconfig/freetype/harfbuzz/fribidi (libass), alsa
# (mpv is built without pulse), dbus (file dialogs), zlib. All of these ship with any
# desktop distro. mpv is built without x11/wayland/vulkan: the app renders
# through the libmpv render API into its own GL context, so mpv needs no
# windowing of its own.
#
# Build deps (ubuntu-24.04 names): build-essential meson ninja-build nasm
# pkg-config cmake curl ca-certificates python3-jinja2 libx11-dev
# libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libwayland-dev
# wayland-protocols libxkbcommon-dev libfreetype-dev libfribidi-dev
# libharfbuzz-dev libfontconfig-dev libasound2-dev zlib1g-dev
# libgl-dev libegl-dev libgles-dev

set -euo pipefail

GLFW_VER=3.4
EPOXY_VER=1.5.10
FFMPEG_VER=7.1
LIBASS_VER=0.17.3
LIBPLACEBO_VER=7.349.0
LIBPLACEBO_COMMIT=1fd3c7bde7b943fe8985c893310b5269a09b46c5
MPV_VER=0.39.0

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PREFIX="$ROOT/build/static-deps"
WORK="$PREFIX/src"
JOBS="$(nproc)"
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig"

mkdir -p "$WORK"

fetch() {  # fetch <url> <sha256>: download once, verify, unpack
    local url="$1" sum="$2" tarball="$WORK/${1##*/}"
    [ -f "$tarball" ] || curl -fsSL --retry 3 --retry-all-errors -o "$tarball" "$url"
    echo "$sum  $tarball" | sha256sum -c --quiet - \
        || { rm -f "$tarball"; echo "checksum mismatch for $url" >&2; exit 1; }
    tar -xf "$tarball" -C "$WORK"
}

done_marker() { echo "$PREFIX/.done-$1"; }

build_glfw() {
    fetch "https://github.com/glfw/glfw/archive/refs/tags/$GLFW_VER.tar.gz" \
        c038d34200234d071fae9345bc455e4a8f2f544ab60150765d7704e08f3dac01
    cmake -S "$WORK/glfw-$GLFW_VER" -B "$WORK/glfw-build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF \
        -DGLFW_BUILD_EXAMPLES=OFF -DGLFW_BUILD_TESTS=OFF -DGLFW_BUILD_DOCS=OFF
    cmake --build "$WORK/glfw-build" -j "$JOBS"
    cmake --install "$WORK/glfw-build"
}

build_epoxy() {
    fetch "https://download.gnome.org/sources/libepoxy/${EPOXY_VER%.*}/libepoxy-$EPOXY_VER.tar.xz" \
        072cda4b59dd098bba8c2363a6247299db1fa89411dc221c8b81b8ee8192e623
    meson setup "$WORK/epoxy-build" "$WORK/libepoxy-$EPOXY_VER" \
        --prefix="$PREFIX" --libdir=lib --buildtype=release \
        --default-library=static -Dtests=false
    ninja -C "$WORK/epoxy-build" -j "$JOBS" install
}

build_ffmpeg() {
    fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz" \
        40973d44970dbc83ef302b0609f2e74982be2d85916dd2ee7472d30678a7abe6
    # --disable-autodetect keeps the build identical whatever dev libs the
    # machine happens to have (no vaapi/bluray/jack/... creep); zlib is
    # re-enabled explicitly (matroska, png). Software decode only.
    (cd "$WORK/ffmpeg-$FFMPEG_VER" && ./configure \
        --prefix="$PREFIX" --enable-gpl --enable-static --disable-shared \
        --enable-pic --disable-programs --disable-doc --disable-debug \
        --disable-autodetect --enable-zlib)
    make -C "$WORK/ffmpeg-$FFMPEG_VER" -j "$JOBS" install
}

build_libass() {
    fetch "https://github.com/libass/libass/releases/download/$LIBASS_VER/libass-$LIBASS_VER.tar.xz" \
        eae425da50f0015c21f7b3a9c7262a910f0218af469e22e2931462fed3c50959
    (cd "$WORK/libass-$LIBASS_VER" && ./configure \
        --prefix="$PREFIX" --libdir="$PREFIX/lib" \
        --enable-static --disable-shared --with-pic \
        --disable-libunibreak)
    make -C "$WORK/libass-$LIBASS_VER" -j "$JOBS" install
}

build_libplacebo() {
    if [ ! -d "$WORK/libplacebo" ]; then
        git clone --depth 1 --branch "v$LIBPLACEBO_VER" --recurse-submodules \
            https://github.com/haasn/libplacebo.git "$WORK/libplacebo"
        # The tag must still name the commit this was written against.
        [ "$(git -C "$WORK/libplacebo" rev-parse HEAD)" = "$LIBPLACEBO_COMMIT" ] \
            || { rm -rf "$WORK/libplacebo"; echo "libplacebo v$LIBPLACEBO_VER is not $LIBPLACEBO_COMMIT" >&2; exit 1; }
    fi
    meson setup "$WORK/libplacebo-build" "$WORK/libplacebo" \
        --prefix="$PREFIX" --libdir=lib --buildtype=release \
        --default-library=static \
        -Dvulkan=disabled -Dopengl=enabled -Ddemos=false \
        -Dshaderc=disabled -Dglslang=disabled -Dlcms=disabled \
        -Dlibdovi=disabled
    ninja -C "$WORK/libplacebo-build" -j "$JOBS" install
}

build_mpv() {
    fetch "https://github.com/mpv-player/mpv/archive/refs/tags/v$MPV_VER.tar.gz" \
        2ca92437affb62c2b559b4419ea4785c70d023590500e8a52e95ea3ab4554683
    meson setup "$WORK/mpv-build" "$WORK/mpv-$MPV_VER" \
        --prefix="$PREFIX" --libdir=lib --buildtype=release \
        --default-library=static \
        -Dlibmpv=true -Dcplayer=false \
        -Dlua=disabled -Djavascript=disabled -Dlibarchive=disabled \
        -Dx11=disabled -Dwayland=disabled -Ddrm=disabled -Dvulkan=disabled \
        -Degl=disabled -Dgbm=disabled \
        -Dalsa=enabled -Dpulse=disabled -Dpipewire=disabled -Djack=disabled \
        -Dsdl2=disabled -Dsndio=disabled -Dopenal=disabled \
        -Duchardet=disabled -Dvdpau=disabled -Dvaapi=disabled \
        -Dlibbluray=disabled -Ddvdnav=disabled -Dcdda=disabled \
        -Drubberband=disabled -Dlcms2=disabled -Dzimg=disabled \
        -Dsixel=disabled -Dvapoursynth=disabled \
        -Dmanpage-build=disabled
    ninja -C "$WORK/mpv-build" -j "$JOBS" install
}

for step in glfw epoxy ffmpeg libass libplacebo mpv; do
    if [ -f "$(done_marker $step)" ]; then
        echo "== $step: already built, skipping"
        continue
    fi
    echo "== building $step"
    "build_$step"
    touch "$(done_marker $step)"
done

echo "== static deps ready in $PREFIX"
