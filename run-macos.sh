#!/bin/sh
# Runs the scene viewer built by the macos-release preset on macOS, through Apple's Game Porting Toolkit
# (Wine with D3DMetal, which translates Direct3D 12 and DXR to Metal). Arguments go to scene_viewer, e.g.
#   ./run-macos.sh --start-scene-index 1 --render-options gi1_godot45=true
# WINE picks another D3DMetal Wine (default: Game Porting Toolkit.app), BUILD_DIR another build,
# WINEPREFIX another prefix (default: a private one inside the build directory).
set -e
cd "$(dirname "$0")"
BUILD_DIR="${BUILD_DIR:-out/build/macos-release}"
EXE="$BUILD_DIR/bin/scene_viewer.exe"
if [ -z "$WINE" ]; then
    for candidate in "/Applications/Game Porting Toolkit.app/Contents/Resources/wine/bin/wine64" \
                     "$(brew --prefix game-porting-toolkit 2>/dev/null)/bin/wine64"; do
        if [ -x "$candidate" ]; then WINE="$candidate"; break; fi
    done
fi
if [ -z "$WINE" ] || [ ! -x "$WINE" ]; then
    echo "No D3DMetal Wine found: install Apple's Game Porting Toolkit or set WINE to its wine64." >&2
    exit 1
fi
if [ ! -f "$EXE" ]; then
    echo "$EXE not found: build it first with" >&2
    echo "  cmake --preset macos-release && cmake --build --preset release-build-macos" >&2
    exit 1
fi
export WINEPREFIX="${WINEPREFIX:-$PWD/$BUILD_DIR/wineprefix}"
export WINEDEBUG="${WINEDEBUG:--all}"
if [ ! -d "$WINEPREFIX/drive_c" ]; then
    echo "Creating Wine prefix in $WINEPREFIX"
    "$WINE" wineboot --init >/dev/null 2>&1
fi
# The scene viewer finds its shaders and assets relative to the source directory, which is the
# working directory here.
exec "$WINE" "$EXE" "$@"
