#!/bin/sh
# The programs a Mac app build compiles for itself, built ahead into one folder, so that a player's Mac needs no Xcode: the NSP script takes them from there when DM_PREBUILT names it.
#   dmhost       the universal Mac host (every game; its profile is a file beside it)      launcher     the app's own start program and settings window
#   *.dylib      the tools' C helpers (native_c.py)
#   mtl_arch     prints this Mac's GPU architecture                                         arm32_xlate  the translator for 32-bit games' code
# They belong to the checkout they were built from: ship the folder with that checkout and no other. The shader compiler is not among them (it comes with macOS; see the front end that sets DM_PREBUILT).
# Usage: prebuild_mac.sh <folder>
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd); OUT=${1:?usage: prebuild_mac.sh <folder>}; mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
unset DM_PREBUILT GAME
make -s -j"$(sysctl -n hw.ncpu)" -C "$REPO/dm/host" host_headers gen/vpx/libvpx.a gen/dav1d/libdav1d.a gen/opus/libopus.a gen/spirv_cross/libspirv_cross.a
make -s -j"$(sysctl -n hw.ncpu)" -C "$REPO/dm/host" gen/dmhost
cp "$REPO/dm/host/gen/dmhost" "$OUT/dmhost"
MIN=$(sed -n 's/^MACOS_MIN := *//p' "$REPO/dm/mac/min_os.mk")
xcrun clang -O2 -Wall -Wextra -Wno-unused-function "-mmacosx-version-min=$MIN" "-I$REPO/dm/host" "$REPO/dm/tools/arm32_xlate.c" -o "$OUT/arm32_xlate"
for c in yaz0 nvn_arch_trim; do src=$(find "$REPO/dm/gfx" -name "$c.c" | head -1); xcrun clang -arch arm64 -O2 -shared "-mmacosx-version-min=$MIN" -o "$OUT/$c.dylib" "$src"; done   # dm/tools/native_c.py
T=$REPO/dm/gfx/tools; L=$REPO/dm/third_party/lzham   # archives of TT Games (dm/gfx/tools/lzham.py) and Serious Engine shaders (vk_gro.py)
xcrun clang++ -arch arm64 -O2 -fno-strict-aliasing -DNDEBUG -fPIC -shared -w "-mmacosx-version-min=$MIN" "-I$L/include" "-I$L/lzhamdecomp" "$L"/lzhamdecomp/*.cpp "$T/lzham_api.cpp" -o "$OUT/lzham.dylib"
xcrun clang++ -arch arm64 -std=c++11 -O2 "-mmacosx-version-min=$MIN" "$T/smolv/decode.cpp" "$T/smolv/smolv.cpp" -o "$OUT/smolv_decode"
cd "$REPO" && PYTHONPATH="$REPO/dm/mac:$REPO/dm/tools:$REPO/scripts" "${PYTHON:-python3}" - "$OUT" "$MIN" <<'PY'
import subprocess, sys, tempfile
from pathlib import Path
import pack_app, build_ipa_from_nsp as nsp
out, minos = Path(sys.argv[1]), sys.argv[2]
def find(*a): return Path(subprocess.run(['xcrun', *a], capture_output=True, text=True, check=True).stdout.strip())
clang, swiftc, sdk = find('--find', 'clang').resolve(), find('--find', 'swiftc'), find('--sdk', 'macosx', '--show-sdk-path').resolve()
with tempfile.TemporaryDirectory() as t:
    exe = Path(t) / 'a/b/c/launcher'; exe.parent.mkdir(parents=True)   # build_launcher works three folders above its output
    pack_app.build_launcher(exe, minos, clang, swiftc, sdk); (out / 'launcher').write_bytes(exe.read_bytes()); (out / 'launcher').chmod(0o755)
    src = Path(t) / 'mtl_arch.m'; src.write_text(nsp.MTL_ARCH_M)
    subprocess.run([str(clang), '-isysroot', str(sdk), f'-mmacosx-version-min={minos}', '-fobjc-arc', '-framework', 'Metal', '-framework', 'Foundation', str(src), '-o', str(out / 'mtl_arch')], check=True)
PY
git -C "$REPO" rev-parse HEAD > "$OUT/commit"
ls -l "$OUT"
