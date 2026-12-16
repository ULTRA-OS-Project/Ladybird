#!/bin/bash
# package-macos.sh - Assemble a standalone Ladybird.app (UltraCanvas UI) and pack it into a .dmg.
# The macOS counterpart of UI/UltraCanvas/package-linux.sh and package-win.sh.
#
# Run from the repo root AFTER building the macOS release, e.g.:
#   cmake --build Build/release --target ladybird WebDriver
#
# Usage:
#   ./UI/UltraCanvas/package-macos.sh [package-name.dmg]
#   BUILD_DIR=Build/release ./UI/UltraCanvas/package-macos.sh
#
# Environment:
#   BUILD_DIR      build directory (default Build/release)
#   DIST_ROOT      staging directory (default dist-macos)
#
# The bundle is laid out by Ladybird's own install rules (UI/cmake/InstallRules.cmake):
#   Ladybird.app/Contents/MacOS/      ladybird + the helper services
#   Ladybird.app/Contents/lib/        liblagom-*.dylib and the vcpkg dylibs they link
#   Ladybird.app/Contents/Resources/  Ladybird's resources
# and upstream's Meta/package-macos-test-bundle.py makes it run on other Macs: bundle-relative rpaths
# in place of the build tree's absolute ones, the libraries it links copied in, and every binary
# signed again (ad hoc, which runs on the machine that downloaded it only after the quarantine flag is
# cleared: see the README in the image). This script adds what the UltraCanvas frontend needs on top:
#   Ladybird.app/Contents/Resources/media/  UltraCanvas UI fonts, icons and images (GetResourcesDir()
#                                           is Contents/Resources/ on macOS, see UltraCanvasConfig.cpp)
#   Ladybird.app/Contents/lib/brew/         the Homebrew libraries the UltraCanvas toolkit links
#                                           (cairo, pango, glib, libvips, ...), relinked to load from here.
#                                           Kept apart from Contents/lib so that a Homebrew library and a
#                                           vcpkg one of the same name (harfbuzz, freetype, ...) can coexist.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/Build/release}"
DIST_ROOT="${DIST_ROOT:-$REPO_ROOT/dist-macos}"
PACKAGE_DMG="${1:-$REPO_ROOT/Ladybird-macOS-$(uname -m)-$(date +%y%m%d).dmg}"

case "$PACKAGE_DMG" in
    /*) ;;
    *) PACKAGE_DMG="$PWD/$PACKAGE_DMG" ;;
esac

if [ ! -f "$BUILD_DIR/CMakeCache.txt" ]; then
    echo "Error: '$BUILD_DIR' is not a configured build directory. Build first, or set BUILD_DIR." >&2
    exit 1
fi

echo "Build dir : $BUILD_DIR"
echo "Output    : $PACKAGE_DMG"

STAGE="$DIST_ROOT/install"
APP="$STAGE/bundle/Ladybird.app"
rm -rf "$DIST_ROOT"
mkdir -p "$DIST_ROOT"

# 1) Ladybird's own install rules put the bundle together, with the vcpkg dylibs in Contents/lib.
echo "Installing the bundle..."
cmake --install "$BUILD_DIR" --prefix "$STAGE" --component ladybird_Runtime --strip

CONTENTS="$APP/Contents"
BREW_LIB="$CONTENTS/lib/brew"
mkdir -p "$BREW_LIB"

# 2) UltraCanvas UI fonts/icons/images and the port's app icon.
echo "Copying UltraCanvas media..."
mkdir -p "$CONTENTS/Resources"
cp -R "$REPO_ROOT/UI/UltraCanvas/UltraCanvasSources/media" "$CONTENTS/Resources/media"
cp -R "$REPO_ROOT/UI/UltraCanvas/res/appicon" "$CONTENTS/Resources/media/appicon"

# 3) Bundle the libraries that come from Homebrew (or any other non-system prefix). Walk every Mach-O
#    file in the bundle, copy each dependency under /opt/homebrew or /usr/local into Contents/lib/brew,
#    and point the reference at the copy; repeat until a full pass copies nothing.
is_macho() { file -b "$1" | grep -q 'Mach-O'; }

is_bundled_prefix() {
    case "$1" in
        /opt/homebrew/* | /usr/local/*) return 0 ;;
        *) return 1 ;;
    esac
}

# The reference a file at $1 uses for a library copied into Contents/lib/brew.
reference_for() {
    local file="$1" name="$2"
    case "$file" in
        "$BREW_LIB"/*) echo "@loader_path/$name" ;;
        "$CONTENTS/lib"/*) echo "@loader_path/brew/$name" ;;
        *) echo "@executable_path/../lib/brew/$name" ;;
    esac
}

echo "Bundling Homebrew libraries..."
while : ; do
    copied=0
    while IFS= read -r -d '' file; do
        is_macho "$file" || continue
        while IFS= read -r dep; do
            is_bundled_prefix "$dep" || continue
            name="$(basename "$dep")"
            if [ ! -e "$BREW_LIB/$name" ]; then
                cp -L "$dep" "$BREW_LIB/$name"
                chmod u+w "$BREW_LIB/$name"
                install_name_tool -id "@rpath/$name" "$BREW_LIB/$name" 2>/dev/null
                echo "  + $name"
                copied=1
            fi
            install_name_tool -change "$dep" "$(reference_for "$file" "$name")" "$file" 2>/dev/null
        done < <(otool -L "$file" | tail -n +2 | awk '{ print $1 }')
    done < <(find "$CONTENTS/MacOS" "$CONTENTS/lib" -type f -print0)
    [ "$copied" -eq 1 ] || break
done
echo "  $(find "$BREW_LIB" -maxdepth 1 -type f | wc -l | tr -d ' ') Homebrew libraries bundled"

# Nothing may still point outside the bundle or the system.
leftovers="$(find "$CONTENTS/MacOS" "$CONTENTS/lib" -type f -print0 \
    | xargs -0 otool -L 2>/dev/null | awk '/^[[:space:]]/ { print $1 }' \
    | grep -E '^(/opt/homebrew|/usr/local)/' | sort -u || true)"
if [ -n "$leftovers" ]; then
    echo "Error: the bundle still references libraries outside it:" >&2
    echo "$leftovers" >&2
    exit 1
fi

# 4) Upstream's relocation pass: rpaths, the vcpkg and lagom libraries the bundle links but the install
#    left out, Qt's platform plugin, and the signatures (install_name_tool invalidated them, and arm64
#    macOS refuses to load unsigned code). It ends by checking that nothing points outside the bundle,
#    then writes a tarball, which is not needed here.
echo "Relocating and signing the bundle..."
python3 "$REPO_ROOT/Meta/package-macos-test-bundle.py" --build-dir "$BUILD_DIR" --install-dir "$STAGE" \
    --output "$DIST_ROOT/Ladybird.tar.gz"
rm -f "$DIST_ROOT/Ladybird.tar.gz"
codesign --verify --strict --verbose=1 "$APP"

# 5) The disk image: the app, a link to /Applications to drag it onto, and a note on opening it.
echo "Creating $PACKAGE_DMG..."
IMAGE_DIR="$DIST_ROOT/image"
mkdir -p "$IMAGE_DIR"
mv "$APP" "$IMAGE_DIR/"
ln -s /Applications "$IMAGE_DIR/Applications"
cat > "$IMAGE_DIR/README.txt" <<'EOF'
Ladybird (UltraCanvas UI) for macOS

This build is not notarized by Apple. After copying Ladybird.app to Applications, clear the
quarantine flag once from Terminal before the first start:

    xattr -dr com.apple.quarantine /Applications/Ladybird.app

or right-click Ladybird.app in Finder, choose Open, and confirm.
EOF
rm -f "$PACKAGE_DMG"
hdiutil create -volname "Ladybird" -srcfolder "$IMAGE_DIR" -ov -format UDZO "$PACKAGE_DMG"

echo ""
echo "=== Package complete ==="
echo "  Staging : $IMAGE_DIR/Ladybird.app"
echo "  Image   : $PACKAGE_DMG"
