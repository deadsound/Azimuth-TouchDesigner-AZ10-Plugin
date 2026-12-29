#!/bin/bash
# Cross-compiles AZ10MovieInTOP.dll and AZ10AudioInCHOP.dll on Linux. See docs/Building.md.
# Usage: build-windows.sh DEPS_PREFIX AZ10_SDK NVCODEC_HEADERS TOOLCHAIN_FILE BUILD_DIR
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); deps=$1 sdk=$2 nv=$3 tc=$4 out=$5
export PKG_CONFIG_LIBDIR=$deps/lib/pkgconfig
cmake -S "$here" -B "$out" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$tc" -DCMAKE_BUILD_TYPE=Release -DAZ10_SDK="$sdk" \
  -DNVCODEC_HEADERS="$nv" -DDEPS_DIR="$deps" -DVulkan_INCLUDE_DIR="$deps/include" -DVulkan_LIBRARY="$deps/include"
cmake --build "$out" --target az_engine az_audio
msvc="clang++ --target=x86_64-pc-windows-msvc -std=c++17 -O2 -fno-exceptions -fno-rtti -fms-extensions -nostdinc++
  -ffreestanding -fno-threadsafe-statics -Wall -Wno-pragma-pack -Wno-invalid-offsetof
  -I$here/cross/msvc_stubs -isystem $here/third_party/touchdesigner -I$here/src"
$msvc -c "$here/src/td_top.cpp" -o "$out/td_top.obj"
$msvc -c "$here/cross/msvc_stubs/runtime.cpp" -o "$out/runtime.obj"
printf 'LIBRARY AZ10MovieInTOP.dll\nEXPORTS\n  FillTOPPluginInfo\n  CreateTOPInstance\n  DestroyTOPInstance\n  AZ10GetClock\n  AZ10GetClockById\n' > "$out/exports.def"
cxx=x86_64-w64-mingw32-g++-posix
L=$deps/lib
$cxx -shared -static -s -o "$out/AZ10MovieInTOP.dll" "$out/td_top.obj" "$out/runtime.obj" "$out/exports.def" \
  "$out/libaz_engine.a" "$out/az10/libaz10_gpu.a" "$out/az10/libaz10_codec.a" \
  $L/libplacebo.a $L/libSPIRV.a $L/libglslang.a $L/libMachineIndependent.a $L/libOSDependent.a $L/libGenericCodeGen.a \
  $L/libglslang-default-resource-limits.a $L/libavformat.a $L/libavcodec.a $L/libavutil.a $L/libzstd.a \
  -lbcrypt -lole32 -luser32 -lshlwapi -lm
$msvc -c "$here/src/td_chop.cpp" -o "$out/td_chop.obj"
printf 'LIBRARY AZ10AudioInCHOP.dll\nEXPORTS\n  FillCHOPPluginInfo\n  CreateCHOPInstance\n  DestroyCHOPInstance\n' > "$out/chop.def"
$cxx -shared -static -s -o "$out/AZ10AudioInCHOP.dll" "$out/td_chop.obj" "$out/runtime.obj" "$out/chop.def" \
  "$out/libaz_audio.a" $L/libavformat.a $L/libavcodec.a $L/libavutil.a -lbcrypt -lole32 -luser32 -lm
# The test kit's clip maker.
clips=$here/../compare/tools/make_clips.cpp
[ ! -f "$clips" ] || $cxx -std=c++20 -O2 -static -s -Wa,-muse-unaligned-vector-move -I"$sdk/include" -I"$deps/include" -o "$out/make_clips.exe" "$clips" \
  "$out/az10/libaz10_codec.a" $L/libavformat.a $L/libavcodec.a $L/libavutil.a $L/libzstd.a -lbcrypt -lole32 -luser32 -lm
# The stand-in host and CUDA driver, for tests under Wine.
$msvc -c "$here/test/fake_host.cpp" -o "$out/fake_host.obj"
$cxx -static -o "$out/fake_host.exe" "$out/fake_host.obj" "$out/runtime.obj"
$cxx -shared -static -I"$here/src" -I"$nv/include" -o "$out/nvcuda.dll" "$here/test/fake_cuda.cpp"
ls -l "$out"/AZ10*.dll
