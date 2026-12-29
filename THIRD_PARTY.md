# Licenses

The code in this repository is [MIT](LICENSE), except Derivative's files below.

## In this repository

`plugin/third_party/touchdesigner` holds header files that belong to Derivative Inc.
They may only be used with TouchDesigner, by people who have accepted its license.
Each file keeps its own notice.

## In the downloads

| Library | Version | License | In |
|---|---|---|---|
| [FFmpeg](https://ffmpeg.org) (libavformat, libavcodec, libavutil) | 7.1 | [LGPL 2.1 or later](plugin/licenses/FFmpeg-LGPLv2.1.txt) | Both DLLs, make_clips |
| [libplacebo](https://code.videolan.org/videolan/libplacebo), changed by us | 7.387.0 | [LGPL 2.1 or later](plugin/licenses/libplacebo-LGPLv2.1.txt) | AZ10MovieInTOP |
| [AZ10 SDK](https://github.com/deadsound/Azimuth-AZ10--Codec), changed by us | 1.1.0 | [MIT](plugin/licenses/AZ10.txt) | AZ10MovieInTOP, make_clips |
| [LZ4](https://github.com/lz4/lz4), inside the AZ10 SDK | 1.10.0 | [BSD 2-Clause](plugin/licenses/lz4.txt) | AZ10MovieInTOP, make_clips |
| [Zstandard](https://github.com/facebook/zstd) | 1.5.7 | [BSD](plugin/licenses/zstd.txt) | AZ10MovieInTOP, make_clips |
| [glslang](https://github.com/KhronosGroup/glslang) | 16.6.0 | [BSD and others](plugin/licenses/glslang.txt) | AZ10MovieInTOP |
| [fast_float](https://github.com/fastfloat/fast_float), inside libplacebo | | [MIT](plugin/licenses/fast_float.txt) | AZ10MovieInTOP |
| [nv-codec-headers](https://github.com/FFmpeg/nv-codec-headers) | 9.1.23.3 | [MIT](plugin/licenses/nv-codec-headers.txt) | AZ10MovieInTOP |
| [MinGW-w64](https://www.mingw-w64.org) and GCC runtime | | [Notices](plugin/licenses/mingw-w64-gcc.txt) | All |

FFmpeg is built without any codecs, and only reads and writes the MOV file structure.

Our changes to libplacebo and the AZ10 SDK are in [plugin/cross](plugin/cross).
The exact sources of FFmpeg, libplacebo and the other libraries are in
`AZ10-TouchDesigner-Third-Party-Sources.zip`, next to the downloads on each release.
[Building.md](docs/Building.md) explains how to rebuild the DLLs with your own copies.

If you pass the DLLs on, include the licenses and a way to get those sources.

## Names

Azimuth is not connected to Derivative or Notch. TouchDesigner is a trademark of
Derivative Inc. NotchLC is made by the creators of Notch, and nothing of theirs is
included here. The test kit makes its NotchLC clips with TouchDesigner's own encoder.
