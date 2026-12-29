# AZ10 for TouchDesigner

Play [AZ10](https://github.com/deadsound/Azimuth-AZ10) video in TouchDesigner, decoded on the GPU, and test it on your own computer.

**8 layers of 4K60, every picture on time, at 31% GPU load.** AZ10 4:2:2 in TouchDesigner on an RTX 4090. [Full results](docs/Results.md)

> **This is a beta.** It has run on a limited number of devices. Try it on yours before you use it in a show, and [tell us what happened](https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/issues/new/choose).

## Downloads

Get these from the [Releases page](https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/releases):

| Download | What it is |
|---|---|
| **AZ10-TouchDesigner-Plugin** | Two operators: **AZ10 Movie In** (TOP) and **AZ10 Audio In** (CHOP). [Install and use](docs/Plugin.md) |
| **AZ10-TouchDesigner-Test-Kit** | Plays AZ10 and NotchLC side by side and measures both. [How to run it](docs/Testing.md) |

To make AZ10 movies from your own footage, use the free [AZ10 Encoder](https://github.com/deadsound/Azimuth-AZ10#az10-encoder) for Windows and Mac.

## What you need

- Windows 10 or 11 and an NVIDIA graphics card with a current driver
- TouchDesigner 2025.33230 or a newer 2025 build
- For the 4K tests, a TouchDesigner license that allows 4K. Non-Commercial does not

## Install the plugin

1. Right-click the downloaded ZIP, choose **Properties**, tick **Unblock** if it is there, and click OK. The DLLs are signed, but Windows can still mark a download as blocked.
2. Extract it. Copy both DLLs to `Documents\Derivative\Plugins`. Create that folder if it is missing.
3. Start TouchDesigner and allow the two plugins when it asks.
4. Add an **AZ10 Movie In** TOP from the **Custom** tab and set **File** to an AZ10 `.mov`.

## AZ10 and NotchLC, 8 layers of 4K60

Here is the performance from a run on a media server with an RTX 4090 and a Core i9-10940X.

| | AZ10 4:2:2 | AZ10 4:4:4 | NotchLC |
|---|---:|---:|---:|
| Pictures on time | 100% | 100% | 95.7% |
| GPU load | 31% | 39% | 42% |
| Processor cores in use | 2.8 | 3.5 | 4.9 |
| GPU memory, whole card | 4.2 GB | 5.0 GB | 3.0 GB |
| Data read for each layer | 206 MB/s | 252 MB/s | 432 MB/s |

Up to 6 layers, all three were perfect. NotchLC's skipped frames at 8 layers may come from this test's short, looping clip, so do not read them as its limit. NotchLC uses less GPU memory, and keeps fine colored text cleaner. [Read the full results and their limits](docs/Results.md).

We make AZ10, so please check our numbers. The [test kit](docs/Testing.md) is the one we used, with its source, and results that go against AZ10 are just as welcome.

## Send us your results

Run the kit, then open a [test results issue](https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/issues/new?template=results.yml) and attach `results_to_share.zip`. It leaves out your computer's name, the log and all file paths.

## More

- [Install and use the plugin](docs/Plugin.md)
- [Run the test kit](docs/Testing.md)
- [Results so far](docs/Results.md)
- [Build it yourself](docs/Building.md)
- [Licenses](THIRD_PARTY.md)

The plugin and test kit code is [MIT](LICENSE). The downloads also contain FFmpeg and libplacebo, which are LGPL.

Azimuth is not connected to Derivative or Notch. TouchDesigner is a trademark of Derivative Inc. NotchLC is made by the creators of Notch. Other names belong to their owners.
