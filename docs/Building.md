# Build it yourself

`plugin/build-all.sh` builds everything from source on Ubuntu 24.04, or WSL on Windows.
It downloads the exact library versions we used, so it needs an internet connection the
first time.

```sh
sudo apt install git patch cmake ninja-build meson nasm clang llvm pkg-config python3-jinja2 g++-mingw-w64-x86-64-posix
git clone https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin
cd Azimuth-TouchDesigner-AZ10-Plugin/plugin
./build-all.sh
```

These end up in `plugin/work/plugin`:

- `AZ10MovieInTOP.dll` and `AZ10AudioInCHOP.dll`
- `make_clips.exe`, which goes in the test kit's `tools` folder

To use your own FFmpeg or libplacebo, change its folder in `plugin/work/src`, delete that
library's folder in `plugin/work/build`, and run the script again.

## Without downloading the libraries

`AZ10-TouchDesigner-Third-Party-Sources.zip` on the
[Releases page](https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/releases)
holds the same library sources. Extract it into `plugin/work/src` before you run the script.

## What is where

| Folder | What it holds |
|---|---|
| `plugin/src` | The two operators, the decoder thread and the CUDA side |
| `plugin/cross` | Build settings and our changes to libplacebo and the AZ10 SDK |
| `plugin/test` | Tests that run without TouchDesigner |
| `plugin/third_party/touchdesigner` | Derivative's operator headers |
| `compare` | The test kit |
| `results` | Results as the kit saved them |

To run the test kit from the source, put `AZ10MovieInTOP.dll` in `compare/Plugins` and
`make_clips.exe` in `compare/tools`.

## How the releases are made

`.github/workflows/release.yml` builds everything from this repository on GitHub's own
machines, signs the two DLLs and `make_clips.exe`, and makes the downloads. It refuses to
package anything that is not validly signed. After testing, `draft.yml` turns those same
files into a release. The published files therefore differ from your
own build by their signature.
