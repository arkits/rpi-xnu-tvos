#!/bin/bash
# Build Mesa's OpenGL ES for tvOS: libOSMesa.8.dylib with the software driver (softpipe) and the Raspberry Pi 4's GPU
# driver (v3d), and the test program that draws with it (userland/mesa/gltest).
# Mesa is 25.0.7 as released, with userland/mesa/v3d-darwin.patch (v3d on Darwin, an OpenGL ES profile for OSMesa, the
# GPU's driver behind OSMesa) and userland/mesa/tvpi-drm (libdrm's calls as calls of the kernel's MiniV3D user client).
# Output: build/userland/libOSMesa.8.dylib and build/userland/tvpi-gltest, ad-hoc signed.
set -euo pipefail
source "$(dirname "$0")/env.sh"
V=25.0.7
SHA=592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6
D=$RPX_ROOT/deps/mesa
S=$D/mesa-$V
U=$RPX_ROOT/userland/mesa
O=$RPX_ROOT/build/userland
mkdir -p "$D" "$O"
cd "$D"
if [ ! -d "$S" ]; then
  [ -f mesa-$V.tar.xz ] || curl -fL -o mesa-$V.tar.xz https://archive.mesa3d.org/mesa-$V.tar.xz
  echo "$SHA  mesa-$V.tar.xz" | shasum -a 256 -c - >/dev/null
  tar xf mesa-$V.tar.xz
  # (a repository of its own: "git diff" in it is how userland/mesa/v3d-darwin.patch is made)
  git -C "$S" init -q && git -C "$S" add -A && git -C "$S" -c user.name=rpi-xnu -c user.email=rpi-xnu@localhost commit -q -m "Mesa $V as released"
fi
if [ ! -d "$S/src/tvpi-drm" ]; then
  patch -d "$S" -p1 -s < "$U/v3d-darwin.patch"
fi
# (the stand-in libdrm is kept in userland/mesa/tvpi-drm; Mesa builds its copy)
mkdir -p "$S/src/tvpi-drm" && cp "$U"/tvpi-drm/* "$S/src/tvpi-drm/"
if [ ! -x venv/bin/meson ]; then
  python3 -m venv venv
  venv/bin/pip -q install meson mako pyyaml packaging
fi
export PATH=$D/venv/bin:$PATH
cat > cross-tvos.ini <<INI
[binaries]
c = ['xcrun', '--sdk', 'appletvos', 'clang', '-target', 'arm64-apple-tvos26.0']
cpp = ['xcrun', '--sdk', 'appletvos', 'clang++', '-target', 'arm64-apple-tvos26.0']
objc = ['xcrun', '--sdk', 'appletvos', 'clang', '-target', 'arm64-apple-tvos26.0']
ar = ['xcrun', 'ar']
ranlib = ['xcrun', 'ranlib']
strip = ['xcrun', 'strip']
pkg-config = 'false'

[host_machine]
system = 'darwin'
subsystem = 'tvos'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'

[properties]
needs_exe_wrapper = true
INI
[ -f build-tvos/build.ninja ] || meson setup build-tvos "$S" --cross-file cross-tvos.ini --wrap-mode=nofallback \
  --prefix=/usr/local --buildtype=release -Db_ndebug=true \
  -Dplatforms= -Dgallium-drivers=softpipe,v3d -Dvulkan-drivers= -Dglx=disabled -Degl=disabled -Dgbm=disabled \
  -Dosmesa=true -Dllvm=disabled -Dshared-glapi=enabled -Dgles1=disabled -Dgles2=enabled -Dopengl=true \
  -Dzstd=disabled -Dxmlconfig=disabled -Dexpat=disabled -Dshader-cache=enabled -Dvalgrind=disabled \
  -Dlibunwind=disabled -Dglvnd=disabled -Dvideo-codecs= -Dtools= -Dgallium-va=disabled \
  -Dlmsensors=disabled -Dbuild-tests=false > meson-setup.log
ninja -C build-tvos > build-tvos.log 2>&1 || { tail -30 build-tvos.log; exit 1; }
cp build-tvos/src/gallium/targets/osmesa/libOSMesa.8.dylib "$O/libOSMesa.8.dylib"
xcrun install_name_tool -id /usr/local/lib/libOSMesa.8.dylib "$O/libOSMesa.8.dylib" 2>/dev/null
xcrun strip -x "$O/libOSMesa.8.dylib" 2>/dev/null
# (its functions' names, for the profiler of userland/eagl/glprof.c: "OFFSET NAME", sorted)
xcrun nm -n --defined-only build-tvos/src/gallium/targets/osmesa/libOSMesa.8.dylib | awk '$2 ~ /^[tT]$/ {sub(/^_/, "", $3); print $1, $3}' > "$O/libOSMesa.8.syms"
codesign -f -s - "$O/libOSMesa.8.dylib" 2>/dev/null
xcrun --sdk appletvos clang -target arm64-apple-tvos26.0 -Os -Wall -Wextra -I"$S/include" \
  -o "$O/tvpi-gltest" "$U/gltest/gltest.c" "$O/libOSMesa.8.dylib" -framework IOSurface -framework CoreFoundation
codesign -f -s - "$O/tvpi-gltest" 2>/dev/null
echo "built $O/libOSMesa.8.dylib ($(du -h "$O/libOSMesa.8.dylib" | cut -f1)) and $O/tvpi-gltest"
