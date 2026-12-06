#!/bin/sh
# 0.7.4 (GitHub #570): the launcher's libSDL3.so.0, built from SDL's release instead of taken from Void's package.
# Void's SDL3 links libxkbcommon (V_1.10.0 symbols) and libwayland-client (wl_display_create_queue_with_name, 1.23)
# directly, so the AppImage didn't start on Ubuntu 24.04 / Mint 22 (xkbcommon 1.6, wayland 1.22). This build loads
# every system library at run time (SDL's own "shared" dependency switches) and is checked for it below.
# Usage (in the build container, from Containerfile.void): build-sdl3.sh   (PREFIX=/usr, WORK=/tmp/sdl3-build)
set -eu
VER=3.4.20   # the same SDL3 as the Windows launcher
SHA256=f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f   # SDL3-3.4.20.tar.gz, release-3.4.20
PREFIX=${PREFIX:-/usr}
WORK=${WORK:-/tmp/sdl3-build}
RE=$(command -v readelf || command -v llvm-readelf) || { echo "build-sdl3.sh: no readelf" >&2; exit 1; }
OD=$(command -v objdump || command -v llvm-objdump) || { echo "build-sdl3.sh: no objdump" >&2; exit 1; }
mkdir -p "$WORK" && cd "$WORK"
[ -f "SDL3-$VER.tar.gz" ] ||
  curl -fsSL -o "SDL3-$VER.tar.gz" "https://github.com/libsdl-org/SDL/releases/download/release-$VER/SDL3-$VER.tar.gz"
echo "$SHA256  SDL3-$VER.tar.gz" | sha256sum -c -
rm -rf "SDL3-$VER" && tar xzf "SDL3-$VER.tar.gz" && cd "SDL3-$VER"
# SDL compiles xkbcommon calls by the HEADER version it finds (cmake/sdlchecks.cmake): with Void's 1.10 headers the
# Wayland driver needs xkb_keymap_mod_get_mask (1.10), and on an older system the whole driver fails to load. Built as
# for xkbcommon 1.0 it uses the older calls SDL keeps for that (SDL_waylandevents.c), which every 1.x has.
grep -q 'if (PC_WAYLAND_xkbcommon_VERSION MATCHES' cmake/sdlchecks.cmake ||
  { echo "build-sdl3.sh: sdlchecks.cmake changed - check the xkbcommon version cap" >&2; exit 1; }
sed -i 's/if (PC_WAYLAND_xkbcommon_VERSION MATCHES/if ("1.0.0" MATCHES/' cmake/sdlchecks.cmake
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_INSTALL_TESTS=OFF \
  -DSDL_DEPS_SHARED=ON -DSDL_X11_SHARED=ON -DSDL_WAYLAND_SHARED=ON -DSDL_WAYLAND_LIBDECOR_SHARED=ON \
  -DSDL_KMSDRM_SHARED=ON -DSDL_ALSA_SHARED=ON -DSDL_PULSEAUDIO_SHARED=ON -DSDL_PIPEWIRE_SHARED=ON \
  -DSDL_HIDAPI_LIBUSB_SHARED=ON -DSDL_JACK=OFF -DSDL_SNDIO=OFF
cmake --build build
# the checks: only libc-level libraries linked directly; no xkbcommon 1.10 / wayland 1.23 symbol versions or names
LIB=$(ls build/libSDL3.so.0.* | head -1)
bad=$("$RE" -d "$LIB" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | grep -v -E '^(libc|libm|libdl|libpthread|librt|ld-linux[-a-z0-9_]*)\.so' || true)
[ -z "$bad" ] || { echo "build-sdl3.sh: libSDL3 links these directly: $bad" >&2; exit 1; }
! "$OD" -T "$LIB" | grep -E 'V_1\.1[0-9]|wl_display_create_queue_with_name|xkb_|wl_' ||
  { echo "build-sdl3.sh: libSDL3 imports xkbcommon / wayland symbols" >&2; exit 1; }
for d in X11 WAYLAND; do
  grep -q "SDL_VIDEO_DRIVER_${d}_DYNAMIC " build/include-config-release/build_config/SDL_build_config.h ||
    { echo "build-sdl3.sh: the $d driver is not loaded at run time" >&2; exit 1; }
done
echo "build-sdl3.sh: $LIB - NEEDED: $("$RE" -d "$LIB" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | tr '\n' ' ')"
echo "build-sdl3.sh: highest glibc version used: $("$OD" -T "$LIB" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"
cmake --install build
