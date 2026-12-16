#!/bin/bash
# package-linux.sh - Assemble a standalone, relocatable Linux distribution of Ladybird
# (UltraCanvas UI) into a .zip that runs on most distros without installing anything.
# Modeled on UI/UltraCanvas/package-win.sh, and reuses the transitive-ldd closure pattern
# from UI/UltraCanvas/UltraCanvasSources/package-linux.sh.
#
# Run from the repo root AFTER building the Linux release, e.g.:
#   ninja -C Build/release ladybird
#
# Usage:
#   ./UI/UltraCanvas/package-linux.sh [package-name.zip]
#   BUILD_DIR=Build/release ./UI/UltraCanvas/package-linux.sh
#   STRIP_BINARIES=1 ./UI/UltraCanvas/package-linux.sh   # strip debug info from the packaged binaries
#   STRIP=llvm-strip-22 STRIP_BINARIES=1 ./UI/UltraCanvas/package-linux.sh   # ... with another strip
#
# Produced layout (matches how Ladybird locates things on Linux, see
# Libraries/LibWebView/Utilities.cpp: resources at <exe>/../share/Lagom, helper services
# at <exe>/../libexec/; and UltraCanvasConfig.cpp: UI fonts at <exe>/../share/media):
#   Ladybird/
#     Ladybird            launcher (sets LD_LIBRARY_PATH -> lib/, then exec bin/ladybird)
#     bin/ladybird        main executable
#     libexec/            the helper services (ladybird-net, ladybird-render, ladybird-image, ...)
#     lib/                liblagom-*.so* + every bundled dependency .so (except glibc + GPU/display),
#                         and the bundled FFmpeg that LibMediaCodecs loads at run time
#
# Every binary finds lib/ through a RUNPATH relative to itself ($ORIGIN/../lib in bin/ and libexec/,
# $ORIGIN in lib/, as Ladybird's own install rules set them), not through the launcher's
# LD_LIBRARY_PATH: Ladybird starts its helpers with an allow-listed environment that leaves it out
# (Libraries/LibWebView/Process.cpp). Needs patchelf.
#     share/Lagom/        Ladybird resources (icons, fonts, themes, ladybird/, about-pages)
#     share/media/        UltraCanvas UI fonts/icons, plus the port's app icon (media/appicon)
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/Build/release}"
DIST_ROOT="${DIST_ROOT:-$REPO_ROOT/dist}"
DIST="$DIST_ROOT/Ladybird"
PACKAGE_ZIP="${1:-$REPO_ROOT/Ladybird-Linux-x64-$(date +%y%m%d).zip}"

# Shared libraries that must come from the host, NOT be bundled: the glibc/loader core,
# and the GPU/GL/driver + display stack that has to match the running system (bundling a
# copy typically yields black windows or crashes on other machines). libstdc++ / libgcc_s
# ARE bundled on purpose so the package runs on older distros.
EXCLUDE_PATTERNS=(
    'ld-linux' 'libc.so' 'libm.so' 'libdl.so' 'libpthread' 'librt.so'
    'libresolv.so' 'libutil.so' 'libnsl.so' 'libnss_' 'libmvec.so'
    'libanl.so' 'libBrokenLocale.so' 'libcrypt.so' 'libthread_db'
    'libGL.so' 'libGLX' 'libGLdispatch' 'libEGL' 'libGLESv1' 'libGLESv2'
    'libOpenGL' 'libglapi' 'libgbm' 'libdrm'
    'libX11' 'libxcb' 'libX11-xcb' 'libwayland'
)

is_excluded() {
    local name="$1" pat
    for pat in "${EXCLUDE_PATTERNS[@]}"; do
        [[ "$name" == "$pat"* ]] && return 0
    done
    return 1
}

# The executable is named `ladybird` since the upstream 2026.50 merge (UI/CMakeLists.txt sets its
# OUTPUT_NAME so that pgrep finds it along with the helpers); older trees named it `Ladybird`.
EXE_NAME=""
for candidate in ladybird Ladybird; do
    if [ -x "$BUILD_DIR/bin/$candidate" ]; then
        EXE_NAME="$candidate"
        break
    fi
done
if ! command -v patchelf >/dev/null 2>&1; then
    echo "Error: patchelf is required (apt install patchelf)." >&2
    exit 1
fi
if [ -z "$EXE_NAME" ]; then
    echo "Error: '$BUILD_DIR/bin/ladybird' not found. Build first (ninja -C Build/release ladybird)," >&2
    echo "       or set BUILD_DIR to your build directory." >&2
    exit 1
fi

echo "Build dir : $BUILD_DIR"
echo "Output    : $PACKAGE_ZIP"

rm -rf "$DIST"
mkdir -p "$DIST"/{bin,libexec,lib,share}

# 1) Main executable. bin/ also holds build-only tools (cranelift-compiler, flapc,
#    generate_*) that end users don't need, so copy just the browser.
echo "Copying executable..."
cp "$BUILD_DIR/bin/$EXE_NAME" "$DIST/bin/"

# 2) Helper services (Ladybird spawns these from <prefix>/libexec/).
echo "Copying helper services..."
for exe in "$BUILD_DIR"/libexec/*; do
    [ -f "$exe" ] || continue
    case "$(basename "$exe")" in
        *Test|*Tests) continue ;;
    esac
    cp "$exe" "$DIST/libexec/"
    echo "  $(basename "$exe")"
done

# 3) Ladybird's own shared libs (liblagom-*.so*). cp -a preserves the versioned symlink
#    chains (.so -> .so.0 -> .so.0.1.0); the *.a static libs are excluded by the glob.
cp -a "$BUILD_DIR"/lib/*.so* "$DIST/lib/"

# 3b) Libraries that Ladybird loads at run time instead of linking them, which the walk below cannot
#     find through ldd: the bundled FFmpeg (LibMediaCodecs dlopens libavcodec-ladybird and
#     libswresample-ladybird by soname, see Meta/CMake/check_for_dependencies.cmake). Their own
#     dependencies from the vcpkg tree (libavutil-ladybird, libvpx, libva-ladybird, ...) are
#     copied with them: the copies would look for those beside themselves, where the walk below
#     cannot find them yet. Their host dependencies are left to the walk.
echo "Copying run-time loaded libraries..."
# All of them first, symlinks included, and only then their dependencies: one of them can be another's
# dependency, and copying it through a symlink copied before its target fails.
ffmpeg_libs=()
while IFS= read -r -d '' lib; do
    cp -a "$lib" "$DIST/lib/"
    echo "  $(basename "$lib")"
    [ -L "$lib" ] || ffmpeg_libs+=("$lib")
done < <(find "$BUILD_DIR/vcpkg_installed" -path '*/debug' -prune -o \
    \( -name 'libavcodec-ladybird.so*' -o -name 'libswresample-ladybird.so*' \) -print0 2>/dev/null)
if [ "${#ffmpeg_libs[@]}" -eq 0 ]; then
    echo "Error: the bundled FFmpeg (libavcodec-ladybird.so*) is not under $BUILD_DIR/vcpkg_installed." >&2
    exit 1
fi
for lib in "${ffmpeg_libs[@]}"; do
    vcpkg_lib_dir="$(cd "$(dirname "$lib")" && pwd -P)"
    while read -r base _arrow resolved _addr; do
        [ "$_arrow" = "=>" ] && [ -f "$resolved" ] || continue
        case "$(realpath "$resolved")" in
            "$vcpkg_lib_dir"/*) ;;
            *) continue ;;
        esac
        is_excluded "$base" && continue
        if [ -e "$DIST/lib/$base" ] || [ -L "$DIST/lib/$base" ]; then
            continue
        fi
        cp -L "$resolved" "$DIST/lib/$base"
        echo "  + $base"
    done < <(LD_LIBRARY_PATH="$vcpkg_lib_dir" ldd "$lib" 2>/dev/null)
done

# 4) Transitive dependency closure. Walk ldd over every exe/.so in the staging tree and
#    pull in each resolved, non-excluded .so; repeat until a full pass adds nothing.
echo "Resolving shared-library dependencies..."
declare -A SKIPPED
copy_deps_once() {
    local added=0 target base _arrow resolved _addr
    while IFS= read -r -d '' target; do
        # ldd lines:  libfoo.so.1 => /path/libfoo.so.1 (0x..)
        while read -r base _arrow resolved _addr; do
            [ "$_arrow" = "=>" ] || continue
            [ -f "$resolved" ] || continue
            if is_excluded "$base"; then
                SKIPPED["$base"]=1
                continue
            fi
            [ -e "$DIST/lib/$base" ] && continue
            cp -L "$resolved" "$DIST/lib/$base"
            echo "  + $base"
            added=1
        done < <(ldd "$target" 2>/dev/null)
    done < <(find "$DIST/bin" "$DIST/libexec" "$DIST/lib" -type f \( -name '*.so*' -o -perm -u+x \) -print0)
    [ "$added" -eq 1 ]
}
while copy_deps_once; do :; done
if [ "${#SKIPPED[@]}" -gt 0 ]; then
    echo "  (left to host: ${!SKIPPED[*]})"
fi
echo "  $(find "$DIST/lib" -maxdepth 1 -name '*.so*' | wc -l) libraries bundled"

# 4a) One copy of a library per process. The system libraries that the UltraCanvas toolkit links can
#     bring an older build of a library that Ladybird links from vcpkg, under another soname. Both
#     export the same unversioned symbols, so a process that loads both binds every caller to
#     whichever loaded first. On Ubuntu 22.04, libvips links libopenslide, which brings SQLite 3.37
#     (libsqlite3.so.0); it loads before vcpkg's SQLite (libsqlite3.so), takes over Ladybird's calls
#     into it, and fails them ("SQL logic error"), so the browser does not start. Where the newer
#     library serves the older one's users, point the older soname at it, so that it loads once
#     (the loader recognizes a file it has already loaded):
#       libsqlite3.so.0   -> libsqlite3.so      SQLite keeps its C interface compatible.
#       libunistring.so.2 -> libunistring.so.5  1.0 changed only u*_uctomb and the line breaking
#                                               functions; GnuTLS, its user here, calls neither.
#     (Ubuntu 22.04's libheif also brings dav1d 0.9, libdav1d.so.5, whose interface differs from
#     vcpkg's libdav1d.so.7; they never meet, as only the media helpers decode AV1 and they load .7.)
for redirect in 'libsqlite3.so.0 libsqlite3.so' 'libunistring.so.2 libunistring.so.5'; do
    read -r older newer <<< "$redirect"
    if [ -f "$DIST/lib/$older" ] && [ -e "$DIST/lib/$newer" ]; then
        rm -f "$DIST/lib/$older"
        ln -s "$newer" "$DIST/lib/$older"
        echo "  $older -> $newer"
    fi
done

# 4b) Point every binary at lib/ relative to itself, in place of the build tree's absolute RUNPATHs.
#     Step 6c checks the result.
echo "Setting relative RUNPATHs..."
for f in "$DIST"/bin/* "$DIST"/libexec/*; do
    [ -L "$f" ] || patchelf --set-rpath '$ORIGIN/../lib' "$f"
done
while IFS= read -r -d '' f; do
    patchelf --set-rpath '$ORIGIN' "$f"
done < <(find "$DIST/lib" -maxdepth 1 -type f -name '*.so*' -print0)

# 5) Resources. Ladybird resolves these as <exe>/../share/Lagom on Linux.
echo "Copying resources (share/Lagom)..."
LAGOM_SRC="$(find "$BUILD_DIR" -type d -name Lagom -path '*/share/*' 2>/dev/null | head -1)"
if [ -z "$LAGOM_SRC" ]; then
    echo "Error: could not find share/Lagom under $BUILD_DIR. Was the build completed?" >&2
    exit 1
fi
cp -r "$LAGOM_SRC" "$DIST/share/Lagom"

# 6) UltraCanvas UI fonts/icons. On Linux UltraCanvasConfig.cpp probes for a media/ dir at
#    <exe>/../share/, so stage the toolkit's media tree there (fonts + default icons).
echo "Copying UltraCanvas media (fonts/icons)..."
cp -r "$REPO_ROOT/UI/UltraCanvas/UltraCanvasSources/media" "$DIST/share/media"
# The splash / app icon (the build stages it at bin/share/media/appicon, see UI/UltraCanvas/CMakeLists.txt).
cp -r "$REPO_ROOT/UI/UltraCanvas/res/appicon" "$DIST/share/media/appicon"

# 6b) Optionally strip debug info and symbol tables the browser does not need at run time. Release
#     builds still carry some (-g1 in RelWithDebInfo), and every bundled system library has its own.
#     STRIP picks the program. Older GNU strip breaks some of the libraries patchelf has rewritten:
#     when patchelf moves a library's .dynamic out of its last segment, that segment keeps no
#     section, and binutils 2.38's strip (Ubuntu 22.04) then moves it in the file but not in memory.
#     glibc refuses the result ("ELF load command address/offset not page-aligned"); ICU's data
#     library hits this, and vcpkg rewrites it with patchelf when it builds ICU. binutils 2.42's
#     strip (Ubuntu 24.04) drops the empty segment, and llvm-strip keeps every segment where it is.
if [ "${STRIP_BINARIES:-0}" = "1" ]; then
    STRIP="${STRIP:-strip}"
    command -v "$STRIP" > /dev/null || { echo "Error: $STRIP not found" >&2; exit 1; }
    echo "Stripping binaries with $STRIP..."
    find "$DIST/bin" "$DIST/libexec" "$DIST/lib" -type f \( -name '*.so*' -o -perm -u+x \) -print0 \
        | xargs -0 -r "$STRIP" --strip-unneeded 2>/dev/null || true
fi

# 6c) Check that every binary loads the way a helper process does, with an empty environment: each
#     library it needs found in lib/ or among the host's own (excluded) libraries, and accepted by
#     the loader. A file that patchelf or strip left with a layout the loader refuses ("ELF load
#     command address/offset not page-aligned") shows up only in ldd's errors, so read those too.
echo "Checking that every binary loads..."
unloadable=""
while IFS= read -r -d '' f; do
    problems="$(env -i PATH=/usr/bin:/bin ldd "$f" 2>&1 | awk '
        /not found/ { print $1 }
        /error while loading shared libraries: / { sub(/.*error while loading shared libraries: /, ""); print }')" || true
    if [ -n "$problems" ]; then
        unloadable+="  ${f#"$DIST"/}: $(echo $problems)"$'\n'
    fi
done < <(find "$DIST/bin" "$DIST/libexec" "$DIST/lib" -type f \( -name '*.so*' -o -perm -u+x \) -print0)
if [ -n "$unloadable" ]; then
    echo "Error: without LD_LIBRARY_PATH, these binaries do not load:" >&2
    printf '%s' "$unloadable" >&2
    exit 1
fi
# The oldest glibc the package runs on: the newest GLIBC_ symbol version any of its binaries needs.
# That is normally the glibc of the system it was built on, so build on the oldest system to support.
glibc_floor="$(find "$DIST/bin" "$DIST/libexec" "$DIST/lib" -type f \( -name '*.so*' -o -perm -u+x \) \
    -exec objdump -T {} + 2>/dev/null | grep -o 'GLIBC_[0-9][0-9.]*' | sed 's/^GLIBC_//' | sort -uV | tail -n 1)" || true
echo "  runs on glibc ${glibc_floor:-(unknown)} or newer (this system has $(getconf GNU_LIBC_VERSION | awk '{ print $2 }'))"

# 7) Launcher. Also points the dynamic loader at bundled lib/ (for the main process only: the
#    helpers do not inherit LD_LIBRARY_PATH, and rely on their RUNPATH), then exec the real exe.
#    Resources are found automatically (bin/../share/Lagom, bin/../libexec).
cat > "$DIST/Ladybird" <<'EOF'
#!/bin/sh
HERE="$(dirname "$(readlink -f "$0")")"
export LD_LIBRARY_PATH="$HERE/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$HERE/bin/__EXE_NAME__" "$@"
EOF
sed -i "s/__EXE_NAME__/$EXE_NAME/" "$DIST/Ladybird"
chmod +x "$DIST/Ladybird"

# 8) Zip it (store the top-level Ladybird/ folder). -y preserves the lib/ symlinks so the
#    archive stays compact instead of tripling every versioned library.
echo "Creating $PACKAGE_ZIP..."
rm -f "$PACKAGE_ZIP"
( cd "$DIST_ROOT" && zip -q -r -y "$PACKAGE_ZIP" Ladybird )

echo ""
echo "=== Package complete ==="
echo "  1 executable, $(find "$DIST/libexec" -maxdepth 1 -type f | wc -l) helpers, $(find "$DIST/lib" -maxdepth 1 -name '*.so*' | wc -l) libraries"
echo "  Staging : $DIST"
echo "  Archive : $PACKAGE_ZIP"
echo ""
echo "Run with: unzip the archive, then ./Ladybird/Ladybird"
