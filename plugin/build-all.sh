#!/bin/bash
# Builds AZ10MovieInTOP.dll and AZ10AudioInCHOP.dll from nothing on Ubuntu 24.04 (WSL works).
#   sudo apt install git patch cmake ninja-build meson nasm clang llvm pkg-config python3-jinja2 g++-mingw-w64-x86-64-posix
#   ./build-all.sh
# The DLLs, and the test kit's make_clips.exe, end up in work/plugin.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=${WORK:-$here/work}; src=$work/src; pre=$work/prefix; b=$work/build
tc=$here/cross/toolchain.cmake
mkdir -p "$src" "$pre" "$b"
get() { [ -d "$src/$1" ] || git -c advice.detachedHead=false clone -q --depth 1 --branch "$2" "$3" "$src/$1"; }
get zstd v1.5.7 https://github.com/facebook/zstd.git
get ffmpeg n7.1 https://github.com/FFmpeg/FFmpeg.git
get glslang vulkan-sdk-1.4.363.0 https://github.com/KhronosGroup/glslang.git
get vulkan-headers vulkan-sdk-1.4.363.0 https://github.com/KhronosGroup/Vulkan-Headers.git
get nv-codec-headers n9.1.23.3 https://github.com/FFmpeg/nv-codec-headers.git
get libplacebo v7.387.0 https://github.com/haasn/libplacebo.git
if [ ! -d "$src/az10" ]; then
  git clone -q https://github.com/deadsound/Azimuth-AZ10--Codec.git "$src/az10"
  git -C "$src/az10" checkout -q 36089fa742f00867c9dbd7b325d27fb51970fc3c
fi
# Our changes. Skipped where they are already in.
change() { ( cd "$1"; patch -p1 -R -s -f --dry-run < "$2" > /dev/null 2>&1 || patch -p1 -s < "$2" ); }
change "$src/az10" "$here/cross/az10-sdk.patch"
[ ! -e "$src/libplacebo/.git" ] ||  # the sources ZIP already holds these
  git -C "$src/libplacebo" submodule update -q --init --depth 1 3rdparty/jinja 3rdparty/markupsafe 3rdparty/Vulkan-Headers 3rdparty/fast_float 3rdparty/glad
change "$src/libplacebo" "$here/cross/libplacebo.patch"

cm() { local name=$1; shift; cmake -S "$1" -B "$b/$name" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$tc" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$pre" -DCMAKE_INSTALL_LIBDIR=lib "${@:2}"; ninja -C "$b/$name" install; }
cm zstd "$src/zstd/build/cmake" -DZSTD_BUILD_SHARED=OFF -DZSTD_BUILD_PROGRAMS=OFF -DZSTD_LEGACY_SUPPORT=OFF
cm vkh "$src/vulkan-headers" -DVULKAN_HEADERS_ENABLE_MODULE=OFF
cm glslang "$src/glslang" -DENABLE_OPT=OFF -DENABLE_GLSLANG_BINARIES=OFF -DBUILD_SHARED_LIBS=OFF -DGLSLANG_TESTS=OFF

# FFmpeg only reads the MOV structure here: no codecs, no network.
mkdir -p "$b/ffmpeg"; cd "$b/ffmpeg"
"$src/ffmpeg/configure" --prefix="$pre" --enable-static --disable-shared --disable-autodetect --disable-everything \
  --disable-programs --disable-doc --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
  --disable-network --enable-demuxer=mov --enable-muxer=mov --enable-protocol=file --enable-cross-compile \
  --cross-prefix=x86_64-w64-mingw32- --cc=x86_64-w64-mingw32-gcc-posix --target-os=mingw32 --arch=x86_64 \
  --extra-cflags=-Wa,-muse-unaligned-vector-move
make -j"$(nproc)" install

cat > "$b/cross.txt" <<X
[binaries]
c = 'x86_64-w64-mingw32-gcc-posix'
cpp = 'x86_64-w64-mingw32-g++-posix'
ar = 'x86_64-w64-mingw32-ar'
strip = 'x86_64-w64-mingw32-strip'
windres = 'x86_64-w64-mingw32-windres'
pkg-config = 'pkg-config'
[properties]
pkg_config_libdir = '$pre/lib/pkgconfig'
[built-in options]
c_args = ['-Wa,-muse-unaligned-vector-move', '-I$pre/include']
cpp_args = ['-Wa,-muse-unaligned-vector-move', '-I$pre/include']
[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
X
[ -f "$b/libplacebo/build.ninja" ] || meson setup "$b/libplacebo" "$src/libplacebo" --cross-file "$b/cross.txt" \
  --prefix="$pre" --libdir=lib --default-library=static --buildtype=release -Dvulkan=enabled -Dvk-proc-addr=disabled \
  -Dopengl=disabled -Dd3d11=disabled -Dglslang=enabled -Dvulkan-sdk="$pre" -Dshaderc=disabled -Dlcms=disabled \
  -Ddovi=disabled -Dlibdovi=disabled -Ddemos=false -Dtests=false -Dunwind=disabled -Dxxhash=disabled
ninja -C "$b/libplacebo" install
bash "$here/build-windows.sh" "$pre" "$src/az10" "$src/nv-codec-headers" "$tc" "$work/plugin"
