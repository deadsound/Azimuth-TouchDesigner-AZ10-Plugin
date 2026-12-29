# Install and use the plugin

Plays AZ10 `.mov` files on NVIDIA graphics cards in TouchDesigner 2025.33230 or a
newer 2025 build on Windows. There are two operators:

- **AZ10 Movie In** (TOP) for the picture
- **AZ10 Audio In** (CHOP) for the sound, locked to a Movie In

This is a beta. Test it on your own computer before you use it in a show.

## Install

1. Before extracting, right-click the ZIP, choose **Properties**, tick **Unblock**
   if it is there, and click OK. The DLLs are signed, but Windows can still mark a
   download as blocked.
2. Extract the ZIP, then do one of these:
   - **Every project:** copy both DLLs from `Plugins` to
     `Documents\Derivative\Plugins`. Create that folder if it is missing.
   - **One project:** put the `Plugins` folder next to your `.toe` file.
3. Start TouchDesigner. It asks once per DLL whether to allow it, and again after
   an update.

The operators are in the OP Create dialog, **Custom** tab, under TOP and CHOP.
Close TouchDesigner before you replace a DLL, and always update both together.

## First check

1. Set **File** to an AZ10 movie.
2. Middle-click the node. It should say **shared on the GPU**.
3. Connect an Info CHOP. With playback running, `late_frames` should stop rising
   after the first second and `gpu_direct` should be 1.

The very first clip takes longer to appear while shaders compile. They are
kept in `%LOCALAPPDATA%\AZ10 for TouchDesigner`.

## Sound

1. Add an **AZ10 Audio In** CHOP and drag the Movie In TOP onto its **AZ10 Movie In** parameter.
2. Connect it to an Audio Device Out CHOP.

The CHOP follows the TOP: play, speed, reverse, cue, loop, timeline lock and
index. One CHOP goes with one TOP. To mix several, add them with a Math CHOP.

| Parameter | What it does |
|---|---|
| Audio Track | Which track of the movie, first is 1 |
| Volume | 1 is the recorded level. Changes are smoothed |
| Audio Offset (ms) | Positive is later, negative earlier. Use it to match screen or speaker delay |
| Sample Rate | Default 48000 Hz. Movies at that rate pass through untouched |

An Info CHOP on it shows `drift_ms` (should stay near 0), `missed` (slices
that were not read from disk in time) and `realigned` (jumps to catch up with
the picture). Speeds beyond 4x are silent.

## Movie In parameters

| Parameter | What it does |
|---|---|
| Play Mode | Sequential, Locked to Timeline, or Specify Index |
| Play, Speed, Loop | Speed can be negative |
| Cue, Cue Pulse, Cue Point | Cue Point is a frame number, first frame 0 |
| Index | Frame to show in Specify Index |
| Pixel Format | 16-bit fixed keeps all 10 bits. 8-bit uses half the memory |
| Premultiply Alpha | On by default. AZ10 v5 stores straight alpha |
| Flip Vertical | Turn on if the picture is upside down |
| Read Ahead | Frames decoded in advance, default 3 |
| Wait for Frame | For rendering to disk. Leave off in a live show. Without it, a jump still waits up to 8 ms, shared by all nodes, so the frame can show at once |

Changing **File** keeps the old picture up until the new movie is ready.

## Smooth playback

Middle-click the Movie In node during playback. It reports the last ten seconds:

| Reading | Meaning |
|---|---|
| Late pictures above 0 | The decoder is behind. Raise Read Ahead, check the disk |
| TouchDesigner skipped frames above 0 | TouchDesigner missed its own 60 fps. Look at the rest of the network, open viewers and windows |
| Both 0, but motion still stutters | The pictures are right and on time. The display path is uneven: see below |

For the display path:

1. Use Perform Mode with one borderless Window COMP and V-Sync on.
2. Run every connected monitor at the same refresh rate, with G-Sync off.
3. Set Windows display scaling to 100%.
4. Set the timeline to the monitor's rate. Derivative's "Perfect Playback" page covers the rest.

**Performance Log** (Image page) writes one line of timing a second to
`az10-performance.csv` beside the DLL.

## GPU memory

A node keeps Read Ahead + 2 pictures in AZ10's own planes, and converts them
straight into its TouchDesigner texture. On an RTX 3070 at 3840x2160 a node
took about 290 MB for 4:2:2 and 395 MB for 4:4:4. RGB and 4:2:0 clips keep
finished pictures instead, 66 MB each in 16-bit. A file change briefly needs
both clips' memory. Lower Read Ahead if you run many large layers.

## Limits

- NVIDIA only. TouchDesigner must run on the NVIDIA GPU.
- Sound must be PCM, as in all AZ10 movies: 16, 24 or 32 bit, or 32-bit float.
- Colors are passed on as encoded (for example Rec. 709 video). The node does
  not convert to a TouchDesigner working color space.
- Each side of the picture can be up to the GPU's texture limit.

## If something is wrong

| You see | Try |
|---|---|
| "...system memory because the GPU refused to share them" | It still plays, but slower. Update the NVIDIA driver. If that does not help, report it with the text in brackets |
| `late_frames` keeps rising | Raise Read Ahead, check disk speed, compare `decode_ms` with 16.6 |
| "Update AZ10MovieInTOP.dll" | Only the CHOP was updated. Copy both DLLs |
| Sound and picture are slightly apart | Set Audio Offset. The Audio Device Out CHOP's own buffer also adds delay |
| The operators are missing | Check that both DLLs are in the right folder and were allowed. Tick **Unblock** in their Properties if it is there, then restart TouchDesigner |
| "TouchDesigner is not running on an NVIDIA GPU" | Windows Settings, Display, Graphics: set TouchDesigner to High performance |

## Report a problem

Open a [problem report](https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/issues/new/choose).
Include the graphics card, driver, TouchDesigner build and the text you see when
you middle-click the node.

## Licenses

The plugin code is MIT. The DLLs also contain FFmpeg, and the TOP contains
libplacebo. Both are LGPL 2.1 or later. The licenses are in the `licenses` folder
of the download. The source, build steps and exact library sources are on the
[Releases page](https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/releases).
If you pass the DLLs on, pass these on too.
