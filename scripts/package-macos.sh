#!/bin/sh
# Build Northlight for release on macOS and package the app as a zip for testers.
#
# Builds the macos-release preset without the tests, signs a copy of the app and
# writes to build/macos-release/dist:
#   Northlight-<version>-macos-<architecture>.zip   Northlight.app
# See docs/building.md, "macOS".
#
# The signature is ad hoc: it names nobody, but it seals the bundle. Without one,
# macOS calls a downloaded app damaged and offers no way to open it; with one, the
# user can allow it in System Settings. There is no hardened runtime, which would
# refuse to load plugins signed by others.
#
# Usage: scripts/package-macos.sh [--skip-build]
#   --skip-build    package what is already in build/macos-release
set -eu

skip_build=0
while [ $# -gt 0 ]; do
    case "$1" in
    --skip-build) skip_build=1; shift ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

root="$(cd "$(dirname "$0")/.." && pwd)"
build="$root/build/macos-release"
built="$build/src/app/northlight_artefacts/Release/Northlight.app"
stage="$build/stage"
dist="$build/dist"
cd "$root"

if [ "$skip_build" -eq 0 ]; then
    cmake --preset macos-release -DNORTHLIGHT_BUILD_TESTS=OFF
    cmake --build --preset macos-release
fi
[ -x "$built/Contents/MacOS/Northlight" ] || { echo "No app at $built" >&2; exit 1; }
for part in MacOS/northlight_plugin_scan Resources/assets/tokens.json Resources/LICENSE.txt \
    Resources/THIRD_PARTY_NOTICES.md; do
    [ -e "$built/Contents/$part" ] || { echo "The app has no Contents/$part" >&2; exit 1; }
done

# The version, as version::full() writes it: only a dev build names its commit.
cache="$build/CMakeCache.txt"
number="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$cache")"
label="$(sed -n 's/^NORTHLIGHT_VERSION_LABEL:STRING=//p' "$cache")"
version="$number${label:+-$label}"
[ "$label" = dev ] && version="$version+$(git rev-parse --short=7 HEAD)"

rm -rf "$stage" "$dist"
mkdir -p "$stage" "$dist"
app="$stage/Northlight.app"
ditto "$built" "$app"
xattr -cr "$app"

# Inside out: the bundle's signature covers the scanner's.
codesign --force --sign - "$app/Contents/MacOS/northlight_plugin_scan"
codesign --force --sign - "$app"
codesign --verify --deep --strict --verbose=2 "$app"

# ditto, not zip: it keeps what the signature covers.
arch="$(lipo -archs "$app/Contents/MacOS/Northlight" | tr ' ' '-')"
name="Northlight-$version-macos-$arch.zip"
ditto -c -k --keepParent "$app" "$dist/$name"
echo "Wrote $dist/$name"
