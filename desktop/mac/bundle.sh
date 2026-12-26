#!/usr/bin/env bash
# fpvDROID.app and its .dmg, from a finished build. On a Mac, with Xcode's command line tools:
#
#   desktop/mac/bundle.sh BUILD_FOLDER VERSION [OUT_FOLDER]
#
# Signed with FPVDROID_SIGN ("Developer ID Application: ..."); without it ad hoc, which runs on this Mac, and on another
# one only after Privacy & Security > Open Anyway. With FPVDROID_NOTARY as well (the name of a keychain profile, made
# once with "xcrun notarytool store-credentials") the .dmg is notarised by Apple, and opens like any other.
#
# No entitlements, on purpose: the app is not in Apple's sandbox, and outside of it USB needs none; the hardened runtime
# that notarising asks for keeps nothing from it either (no code is made at run time in the process: Metal's shader
# compiler is a process of the system's own).
set -euo pipefail

[ $# -ge 2 ] || { sed -n '2,5s/^# \{0,1\}//p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
build=$1 version=$2 out=${3:-$1}
program=$build/fpvdroid
app=$out/fpvDROID.app
dmg=$out/fpvDROID-$version.dmg
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "A version is X.Y.Z, not $version" >&2; exit 2; }
[ -x "$program" ] || { echo "No $program: build it first" >&2; exit 1; }

# Everything but the system's own is linked in. A library of Homebrew's (SDL3, if CMake has found one there) is on no
# other Mac.
others=$(otool -L "$program" | awk '/^\t/ && $1 !~ "^(/System/|/usr/lib/)" { print $1 }')
if [ -n "$others" ]; then
  echo "Linked with libraries that other Macs have not: $others" >&2
  echo "Configure with -DCMAKE_DISABLE_FIND_PACKAGE_SDL3=ON" >&2
  exit 1
fi

# ---- the app ----
rm -rf "$app" "$dmg"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
cp "$program" "$app/Contents/MacOS/fpvdroid"
python3 "$here/icon.py" "$app/Contents/Resources/fpvDROID.icns"
cmake --install "$build" --component app --prefix "$app/Contents/Resources"  # the licences: cmake/install.cmake
# the oldest macOS it runs on is what it was compiled for (CMAKE_OSX_DEPLOYMENT_TARGET)
minos=$(otool -l "$program" | awk '$1 == "minos" { print $2; exit }')
[ -n "$minos" ] || { echo "$program does not say which macOS it is for" >&2; exit 1; }
sed -e "s/@VERSION@/$version/" -e "s/@MINOS@/$minos/" "$here/Info.plist.in" > "$app/Contents/Info.plist"
plutil -lint "$app/Contents/Info.plist"

if [ -n "${FPVDROID_SIGN:-}" ]; then
  codesign --force --options runtime --timestamp --sign "$FPVDROID_SIGN" "$app"
else
  codesign --force --sign - "$app"
fi
codesign --verify --strict --verbose=2 "$app"

# ---- the disk image: the app, and Applications to drop it on ----
image=$(mktemp -d)
trap 'rm -rf "$image"' EXIT
cp -R "$app" "$image/"
ln -s /Applications "$image/Applications"
# (at times "Resource busy", while macOS itself still looks at what was written here: again, a little later)
for try in 1 2 3 4 5; do
  ! hdiutil create -volname fpvDROID -srcfolder "$image" -fs HFS+ -format UDZO -ov "$dmg" || break
  [ $try -lt 5 ] || exit 1
  sleep 5
done
if [ -n "${FPVDROID_SIGN:-}" ]; then
  codesign --timestamp --sign "$FPVDROID_SIGN" "$dmg"
  if [ -n "${FPVDROID_NOTARY:-}" ]; then
    xcrun notarytool submit "$dmg" --keychain-profile "$FPVDROID_NOTARY" --wait
    xcrun stapler staple "$dmg"  # (fails where Apple has refused it: "notarytool log" says why)
    spctl --assess --type open --context context:primary-signature --verbose "$dmg"
  fi
fi
echo "$dmg"
