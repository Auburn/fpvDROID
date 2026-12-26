#!/usr/bin/env bash
# The desktop app and its packages, for the system this runs on (on Windows in Git Bash; what each needs installed:
# docs/desktop.md, Building):
#
#   scripts/build-desktop-app.sh build      the app and its tests, in build/desktop-app
#   scripts/build-desktop-app.sh test       the tests
#   scripts/build-desktop-app.sh package    the packages, in build/desktop-app/packages:
#       Windows    fpvdroid-windows-x64.zip, and where Inno Setup is installed fpvdroid-windows-x64-setup.exe
#       Linux      fpvdroid-linux-x64.tar.gz and .deb
#       macOS      fpvdroid-macos-universal.dmg, for Apple silicon and Intel (signed as desktop/mac/bundle.sh says)
#     and in build/desktop-app/symbols, for no package: what the places in a crash log are read with (docs/desktop.md)
#   scripts/build-desktop-app.sh            all three
#
# FPVDROID_BUILD: another folder to build in. FPVDROID_RELEASE=ON: one of the project's releases, which looks for a newer
# one. CMAKE_ARGS: more for the configure. CMAKE_BUILD_PARALLEL_LEVEL: how many jobs. With CI set, whatever keeps a
# package from being whole is an error; without it, a warning.
set -euo pipefail
umask 022
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${FPVDROID_BUILD:-$ROOT/build/desktop-app}
OUT=$BUILD/packages
SYMBOLS=$BUILD/symbols
STAGE=$BUILD/stage/fpvdroid
VERSION=$(sed -n 's/^ *versionName = "\([0-9.]*\)".*/\1/p' "$ROOT/android/app/build.gradle.kts")

fail() {
  echo "build-desktop-app: $1" >&2
  exit 1
}

lacking() {
  [ -z "${CI:-}" ] || fail "$1"
  echo "build-desktop-app: warning: $1" >&2
}

case "$(uname -s)" in
  MINGW* | MSYS*) SYSTEM=windows ;;
  Linux) SYSTEM=linux ;;
  Darwin) SYSTEM=macos ;;
  *) fail "Windows, Linux or macOS, not $(uname -s)" ;;
esac
case "$(uname -m)" in
  x86_64) ARCH=x64 ;;
  arm64 | aarch64) ARCH=arm64 ;;
  *) ARCH=$(uname -m) ;;
esac
[ $SYSTEM != macos ] || ARCH=universal
NAME=fpvdroid-$SYSTEM-$ARCH

if [ $SYSTEM = windows ]; then
  # Visual Studio's own clang++, ahead of any other: its C++ library turns away one older than it was made for. And its
  # CMake and Ninja, where there are no others.
  VSWHERE="$(cygpath -u "$(printenv 'ProgramFiles(x86)')")/Microsoft Visual Studio/Installer/vswhere.exe"
  VS=$("$VSWHERE" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Llvm.Clang -property installationPath \
    2> /dev/null | tr -d '\r') || true
  [ -n "$VS" ] || fail "no Visual Studio (or its Build Tools) with \"C++ Clang tools for Windows\""
  VS=$(cygpath -u "$VS")
  PATH="$VS/VC/Tools/Llvm/x64/bin:$PATH:$VS/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin"
  PATH="$PATH:$VS/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja"
fi

build() {
  local args=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DFPVDROID_RELEASE="${FPVDROID_RELEASE:-OFF}")
  # SDL3 from source and linked in: an installed one is on nobody else's computer
  args+=(-DCMAKE_DISABLE_FIND_PACKAGE_SDL3=ON)
  if [ $SYSTEM = macos ]; then
    # (twice the compiling. While working on it: CMAKE_ARGS=-DCMAKE_OSX_ARCHITECTURES=arm64)
    args+=("-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0)
  elif [ $SYSTEM = windows ]; then
    # (by its whole path: with the name alone, a `cmake --build` by hand in a shell that has no clang on its path spoils
    # the folder, and from then on nothing in it links: "undefined symbol: itoa")
    local llvm
    llvm=$(cygpath -m "$VS/VC/Tools/Llvm/x64/bin")
    args+=(-DCMAKE_C_COMPILER="$llvm/clang.exe" -DCMAKE_CXX_COMPILER="$llvm/clang++.exe")
  else
    args+=(-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++)
  fi
  # The C++ library linked in as well: Microsoft's is no part of Windows, and a Linux may have an older one. And with the
  # line of the sources that each place in the program is of (a crash log names places), which package() keeps in a file
  # of its own: the program is as big and as fast as without. (/OPT: the linker would leave unused code in with them.
  # /PDBALTPATH: that file by its name alone, without the folder it was built in)
  if [ $SYSTEM = windows ]; then
    args+=(-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded)
    args+=(-DCMAKE_EXE_LINKER_FLAGS="-Xlinker /OPT:REF -Xlinker /OPT:ICF -Xlinker /PDBALTPATH:%_PDB%")
    args+=(-DCMAKE_C_FLAGS="-gline-tables-only -gcodeview" -DCMAKE_CXX_FLAGS="-gline-tables-only -gcodeview")
  elif [ $SYSTEM = linux ]; then
    args+=(-DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc")
    args+=(-DCMAKE_C_FLAGS=-gline-tables-only -DCMAKE_CXX_FLAGS=-gline-tables-only)
  fi
  # shellcheck disable=SC2086  # (words, as they are meant to be)
  cmake -S "$ROOT/desktop" -B "$BUILD" "${args[@]}" ${CMAKE_ARGS:-}
  # (-k 0: every error there is, not the first alone)
  cmake --build "$BUILD" -- -k 0
}

run_tests() {
  # Beside other work screen_loop_tests is no test of the code: it holds the render loop to the clock.
  local args=(--test-dir "$BUILD" --output-on-failure --timeout 600 -j "${CMAKE_BUILD_PARALLEL_LEVEL:-4}")
  [ -z "${CI:-}" ] || args+=(-E '^screen_loop_tests$')
  ctest "${args[@]}"
}

# It loads, and is the version the packages are named for
starts() {
  local says
  says=$("$1" --version | tr -d '\r') || fail "$1 does not start"
  [[ $says == "fpvDROID $VERSION "* ]] || fail "$1 is \"$says\", not version $VERSION"
  echo "$says"
}

package_windows() {
  local program needs
  for program in fpvdroid.exe fpvdroid_driver.exe; do
    # Nothing but what every Windows has
    needs=$(llvm-readobj --coff-imports "$STAGE/$program" | tr -d '\r' | sed -n 's/^  Name: //p' | sort -fu)
    [ -n "$needs" ] || fail "cannot tell which DLLs $program needs"
    ! grep -i -E '^(msvc|vcruntime|concrt|vcomp|lib)' <<< "$needs" || fail "$program needs these, which Windows has not"
    while read -r dll; do
      [[ $dll == api-ms-win-* ]] || [ -e "$(cygpath -S)/$dll" ] || fail "$program needs $dll, which is not in System32"
    done <<< "$needs"
  done
  [[ $(llvm-readobj --file-headers "$STAGE/fpvdroid.exe") == *IMAGE_SUBSYSTEM_WINDOWS_GUI* ]] ||
    fail "fpvdroid.exe is a console program: a black window would open with it"

  starts "$STAGE/fpvdroid.exe"
  cp "$BUILD/fpvdroid.pdb" "$SYMBOLS/"
  (cd "$STAGE/.." && cmake -E tar cf "$(cygpath -m "$OUT")/$NAME.zip" --format=zip fpvdroid)

  local iscc
  iscc=$(command -v ISCC || true)
  [ -n "$iscc" ] || iscc="$(cygpath -u "$(printenv 'ProgramFiles(x86)')")/Inno Setup 6/ISCC.exe"
  if [ -x "$iscc" ]; then
    MSYS2_ARG_CONV_EXCL='*' "$iscc" /Qp "/DVersion=$VERSION" "/DFrom=$(cygpath -w "$STAGE")" "/O$(cygpath -w "$OUT")" \
      "/F$NAME-setup" "$(cygpath -w "$ROOT/desktop/windows/fpvdroid.iss")"
  else
    lacking "no installer: Inno Setup 6 is not there"
  fi
}

# The Debian package of each library the program is linked with (Ubuntu's names, from 24.04 on)
debian_package() {
  case "$1" in
    libEGL.so.1) echo libegl1 ;;
    libGLESv2.so.2) echo libgles2 ;;
    libwayland-client.so.0) echo libwayland-client0 ;;
    libwayland-egl.so.1) echo libwayland-egl1 ;;
    libX11.so.6) echo libx11-6 ;;
    libXrandr.so.2) echo libxrandr2 ;;
    libc.so.6 | libm.so.6 | ld-linux*) ;;  # with their version, below
    *) return 1 ;;
  esac
}

package_linux() {
  local program=$STAGE/bin/fpvdroid sdl
  objcopy --only-keep-debug "$program" "$SYMBOLS/fpvdroid.debug"
  strip "$program"
  starts "$program"
  sdl=$(cat "$BUILD"/_deps/sdl3-build/include-config-*/build_config/SDL_build_config.h) || fail "no SDL3 was built"
  grep -q '^#define SDL_VIDEO_DRIVER_WAYLAND 1' <<< "$sdl" || lacking "SDL3 was built without Wayland"
  grep -q '^#define SDL_VIDEO_DRIVER_X11 1' <<< "$sdl" || lacking "SDL3 was built without X11"
  grep -q '^#define SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_LIBDECOR' <<< "$sdl" ||
    lacking "SDL3 was built without libdecor-0-dev: the window has no title bar on GNOME"
  grep -q '^#define HAVE_DBUS_DBUS_H' <<< "$sdl" ||
    lacking "SDL3 was built without libdbus-1-dev: no dialog for a folder, and GNOME and KDE turn the screen off"
  grep -q '^#define SDL_VIDEO_DRIVER_X11_XSCRNSAVER 1' <<< "$sdl" ||
    lacking "SDL3 was built without libxss-dev: a plain X server turns the screen off"

  # What it is linked with, and what SDL loads as it starts
  local needs libc library from depends
  needs=$(readelf --dynamic --wide "$program" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p')
  libc=$(readelf --version-info --wide "$program" | grep -o 'GLIBC_2\.[0-9]*' | sort -uV | tail -1)
  depends="libc6 (>= ${libc#GLIBC_})"
  for library in $needs; do
    from=$(debian_package "$library") || fail "bin/fpvdroid needs $library, which no package is known for"
    [ -z "$from" ] || depends+=", $from"
  done
  depends+=", libwayland-cursor0, libxkbcommon0, libxext6, libxcursor1, libxi6, libxfixes3, libxss1, libdbus-1-3"
  echo "needs ${libc/_/ } or newer, and: $(tr '\n' ' ' <<< "$needs")"

  tar -C "$STAGE/.." --owner=0 --group=0 --numeric-owner -czf "$OUT/$NAME.tar.gz" fpvdroid

  local deb=$BUILD/stage/deb arch made
  if ! command -v dpkg-deb > /dev/null; then
    lacking "no .deb: dpkg-deb is not there"
    return
  fi
  arch=$(dpkg --print-architecture)
  # The package's version goes up with every commit, by its time: apt can take a package of the version it has for the one
  # it has, and leave that in.
  made=$(TZ=UTC git -C "$ROOT" log -1 --format=+%cd --date=format-local:%Y%m%d%H%M) || made=
  rm -rf "$deb"
  mkdir -p "$deb/DEBIAN"
  cp -R "$STAGE" "$deb/usr"
  sed -e "s/@VERSION@/$VERSION$made/" -e "s/@ARCH@/$arch/" -e "s/@SIZE@/$(du -sk "$deb/usr" | cut -f1)/" \
    -e "s/@DEPENDS@/$depends/" "$ROOT/desktop/linux/deb/control.in" > "$deb/DEBIAN/control"
  install -m 755 "$ROOT/desktop/linux/deb/postinst" "$ROOT/desktop/linux/deb/prerm" "$deb/DEBIAN/"
  {
    echo "fpvDROID, https://github.com/Auburn/fpvDROID"
    echo
    echo "GPL-2.0: /usr/share/common-licenses/GPL-2. What it takes from other projects, under their own licences:"
    echo "THIRD_PARTY_NOTICES.txt and the LICENSE files beside this one."
  } > "$deb/usr/share/doc/fpvdroid/copyright"
  rm "$deb/usr/share/doc/fpvdroid/LICENSE.txt"
  dpkg-deb --root-owner-group --build "$deb" "$OUT/$NAME.deb"
  dpkg --compare-versions "$(dpkg-deb --field "$OUT/$NAME.deb" Version)" gt "$VERSION" ||
    lacking "the .deb's version is plain $VERSION: Git does not say of when the commit is"
}

package_macos() {
  local archs
  starts "$BUILD/fpvdroid"
  archs=$(lipo -archs "$BUILD/fpvdroid")
  [[ " $archs " == *" arm64 "* && " $archs " == *" x86_64 "* ]] || lacking "fpvdroid is for $archs alone, not universal"
  bash "$ROOT/desktop/mac/bundle.sh" "$BUILD" "$VERSION" "$BUILD/stage"
  mv "$BUILD/stage/fpvDROID-$VERSION.dmg" "$OUT/$NAME.dmg"
}

package() {
  [[ $VERSION =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail "no versionName = \"X.Y.Z\" in android/app/build.gradle.kts"
  rm -rf "$BUILD/stage" "$OUT" "$SYMBOLS"
  mkdir -p "$BUILD/stage" "$OUT" "$SYMBOLS"
  [ $SYSTEM = macos ] || cmake --install "$BUILD" --component app --prefix "$STAGE"
  package_$SYSTEM
  ls -l "$OUT"
}

case "${1:-all}" in
  build) build ;;
  test) run_tests ;;
  package) package ;;
  all)  # (not "build && ...": what fails inside a function called so ends nothing)
    build
    run_tests
    package
    ;;
  *) sed -n '2,18s/^# \{0,1\}//p' "$0" && exit 2 ;;
esac
