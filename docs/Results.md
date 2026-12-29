# Results so far

Everything here was measured inside TouchDesigner with the [test kit](Testing.md).
We make AZ10, so check these numbers on your own computer and [send us yours](https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/issues/new?template=results.yml).

**So far this is one run on one computer.** We also tested a laptop with an RTX 3070,
but left its speed results out: other programs were running and a Thunderbolt device was
attached during the test. We will test it again properly.

## Speed: RTX 4090

Core i9-10940X, 64 GB memory, GPU driver 621.47, Windows 11, TouchDesigner 2025.33550,
display at 60 Hz. 3840 x 2160 at 60 fps, tested 2026-12-28.

| Player | Layers | Pictures on time | Frames skipped | GPU load | Processor cores | GPU memory, whole card | Power |
|---|---:|---:|---:|---:|---:|---:|---:|
| AZ10&nbsp;4:2:2 | 1 | 100.0% | 0 | 6% | 0.4 | 1.9 GB | 59 W |
| AZ10&nbsp;4:2:2 | 2 | 100.0% | 0 | 9% | 0.6 | 2.2 GB | 64 W |
| AZ10&nbsp;4:2:2 | 3 | 100.0% | 0 | 12% | 0.9 | 2.6 GB | 68 W |
| AZ10&nbsp;4:2:2 | 4 | 100.0% | 0 | 17% | 1.3 | 2.9 GB | 74 W |
| AZ10&nbsp;4:2:2 | 6 | 100.0% | 0 | 24% | 2.0 | 3.6 GB | 83 W |
| AZ10&nbsp;4:2:2 | 8 | 100.0% | 0 | 31% | 2.8 | 4.2 GB | 92 W |
| AZ10&nbsp;4:4:4 | 1 | 100.0% | 0 | 7% | 0.5 | 2.0 GB | 60 W |
| AZ10&nbsp;4:4:4 | 2 | 100.0% | 0 | 10% | 0.7 | 2.3 GB | 65 W |
| AZ10&nbsp;4:4:4 | 3 | 100.0% | 0 | 13% | 1.1 | 2.8 GB | 70 W |
| AZ10&nbsp;4:4:4 | 4 | 100.0% | 0 | 18% | 1.4 | 3.2 GB | 76 W |
| AZ10&nbsp;4:4:4 | 6 | 100.0% | 0 | 26% | 2.3 | 3.9 GB | 86 W |
| AZ10&nbsp;4:4:4 | 8 | 100.0% | 0 | 39% | 3.5 | 5.0 GB | 96 W |
| NotchLC | 1 | 100.0% | 0 | 10% | 0.5 | 1.6 GB | 59 W |
| NotchLC | 2 | 100.0% | 0 | 14% | 0.8 | 1.9 GB | 63 W |
| NotchLC | 3 | 100.0% | 0 | 19% | 1.2 | 2.0 GB | 67 W |
| NotchLC | 4 | 100.0% | 0 | 25% | 1.8 | 2.1 GB | 71 W |
| NotchLC | 6 | 100.0% | 0 | 34% | 3.2 | 2.5 GB | 79 W |
| NotchLC | 8 | 95.7% | 18 (best of 3) | 42% | 4.9 | 3.0 GB | 99 W |

Jumping to a random frame typically took 17 ms, about one frame, with all three.
GPU memory came back fully after the players were deleted.

### How to read this

- **Pictures on time** counts pictures that showed on exactly the right frame, in every
  layer, over 8 seconds.
- **GPU load, memory and power** are for the whole graphics card, not only the player.
  Load is how much of the time the card was busy.
- **NotchLC at 8 layers** skipped 24, 18 and 22 frames in three tries. The best one is shown.
  The stalls look tied to the clip starting over. NotchLC and AZ10 4:4:4 used a 2.5 second
  clip, and AZ10 4:2:2 a 5 second one. A longer clip may stall less often.
- **8 layers is the most the kit tests.** The 4090 was not close to its limit with AZ10.
- How busy the computer was before the test was not recorded. The kit now records it.

## Picture quality

PSNR against the 16-bit originals, in decibels. Higher is closer. Bold marks the best, and any
within half a decibel of it. AZ10 is at its default quality 10, NotchLC at Optimal.
Two computers gave identical numbers.

| Picture | AZ10 4:2:2 | AZ10 4:4:4 | NotchLC |
|---|---:|---:|---:|
| **Pictures** | | | |
| Gray ramp | **68.5** | **68.5** | 62.5 |
| Near-black ramp | **69.6** | **69.6** | 62.7 |
| Slow mid-gray ramp | **69.5** | **69.5** | 62.3 |
| Pure color ramps | **66.2** | 65.6 | 59.6 |
| Color to color blends | **64.6** | **64.1** | 58.4 |
| Dusk sky | **64.2** | **64.1** | 56.2 |
| Hue and saturation field | **63.9** | **63.5** | 55.0 |
| Soft colored glows | **64.5** | **64.1** | 55.2 |
| Dusk sky with fine grain | **55.2** | **55.1** | **54.9** |
| Fine colored text and lines | 19.6 | 45.7 | **53.5** |
| Brightness zone plate | **46.6** | **46.6** | 37.1 |
| Color zone plate | 19.1 | **44.1** | 26.8 |
| Confetti | 32.9 | **44.3** | 38.0 |
| Heavy color grain | 28.8 | **39.6** | 28.9 |
| Hard colored edges | 32.5 | **50.2** | 44.0 |
| Average file size, MB a picture | 1.83 | 2.57 | 2.57 |
| **Transparency** | | | |
| Alpha ramp | **71.0** | **71.0** | 58.7 |
| Smoke | **71.5** | **71.4** | 59.1 |
| Soft glow | **71.4** | **71.3** | 59.6 |
| Title and lower third | **76.6** | **76.6** | 60.8 |
| Average file size, MB a picture | 1.90 | 2.00 | 1.90 |

- **Both AZ10 formats are closer** on gradients, transparency and brightness detail.
- **NotchLC is closest on fine colored text and lines,** 1 to 3 pixels wide, with a smaller
  file for that picture. It also beats AZ10 4:2:2 on hard colored edges, confetti and
  fine color patterns.
- **AZ10 4:2:2 stores color at half width,** which is why. Use 4:4:4 for colored text,
  logos and graphics.
- **File size:** AZ10 4:2:2 averaged 29% smaller than NotchLC on these pictures. AZ10 4:4:4
  was the same size. With transparency, all three were close.

These pictures are synthetic and picked to be difficult. They show where each codec bends, not
how a normal show looks. TouchDesigner shows NotchLC brightness at 10-bit, although the codec
stores 12-bit, so other NotchLC players may do better.

### Fine colored text

| Original | NotchLC Optimal |
|---|---|
| ![Colored text, original](images/colour_text_master_normal.png) | ![Colored text, NotchLC](images/colour_text_notchlc_optimal_normal.png) |
| **AZ10 4:2:2** | **AZ10 4:4:4** |
| ![Colored text, AZ10 4:2:2](images/colour_text_az10_422_q10_normal.png) | ![Colored text, AZ10 4:4:4](images/colour_text_az10_444_q10_normal.png) |

### Dusk sky, contrast raised 10 times

| Original | NotchLC Optimal |
|---|---|
| ![Dusk sky, original](images/dusk_master_stretch.png) | ![Dusk sky, NotchLC](images/dusk_notchlc_optimal_stretch.png) |
| **AZ10 4:2:2** | **AZ10 4:4:4** |
| ![Dusk sky, AZ10 4:2:2](images/dusk_az10_422_q10_stretch.png) | ![Dusk sky, AZ10 4:4:4](images/dusk_az10_444_q10_stretch.png) |

## The files behind this page

[results/rtx-4090-core-i9-10940x](../results/rtx-4090-core-i9-10940x) holds every
measurement as the kit saved it, without the computer's name.
