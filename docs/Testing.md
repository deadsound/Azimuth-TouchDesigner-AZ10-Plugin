# Run the test kit

The kit plays AZ10 and NotchLC in TouchDesigner and measures both the same way.
Nothing needs installing except TouchDesigner.

## What the computer needs

- An NVIDIA graphics card with a current driver
- TouchDesigner 2025.33230 or a newer 2025 build, with a license that allows 4K.
  Non-Commercial limits the picture size, and the kit will stop and say so
- 8 GB free on a fast internal drive. The kit makes about 6 GB of test clips on its
  first run. Do not run it from a USB stick

## Before you test

- Close everything else: browsers, updates, AI assistants, other shows. The kit
  checks how busy the computer is and notes it in the results
- Plug laptops in, and set Windows power mode to Best performance
- Set the display to exactly 60 Hz. At 59.94 or 59.98 Hz TouchDesigner skips frames
  in short bursts, whatever is playing. The report warns you about this

## Run it

1. Before extracting, right-click the ZIP, choose **Properties**, tick **Unblock**
   if it is there, and click OK. Then extract it to an internal drive.
2. Open a new 60 fps TouchDesigner project. Drag **build_compare.py** into the
   network, right-click the DAT it makes and choose **Run Script**.
3. If TouchDesigner asks about AZ10MovieInTOP.dll, allow it.
4. On **az10_vs_notchlc**, open the **Run** page and turn on **Run All Tests**.
   The first time takes about 25 to 30 minutes, including making the clips. It
   switches itself off. Leave the computer alone meanwhile.
5. Turn on **Open Report**.

To stop a test, turn its switch off. If TouchDesigner closes during the speed test,
start it again and it goes on from there. When TouchDesigner skips frames in a speed
run, that run is repeated up to three times and the best one counts, for every codec.

## Share your results

Open a [test results issue](https://github.com/deadsound/Azimuth-TouchDesigner-AZ10-Plugin/issues/new?template=results.yml)
and attach **results_to_share.zip** from `results\COMPUTER-NAME`. It holds the
hardware, driver, display model and measurements. It leaves out the computer's name,
the log and all file paths. You can open it and check before you send it.

## What is tested

| Test | What it does |
|---|---|
| Memory | Plays and deletes players, and checks that GPU memory comes back |
| Speed | Plays 1 to 8 layers of 4K60 in AZ10 4:2:2, AZ10 4:4:4 and NotchLC. Counts the pictures that arrive on the right frame, and records GPU load, processor use, power, and random jumps |
| Quality | Compares gradients, colored text, grain, edges and transparency with the 16-bit originals. It gave identical numbers on the first two computers we tried |
| Hitch Test | Not part of Run All. Use it when TouchDesigner skips frames. It takes about 5 minutes and shows whether the players, TouchDesigner or a monitoring tool is behind it |

Each test also has its own switch on the **Run** page.

## Compare several computers

Each computer saves to its own folder in `results`. Copy those folders into one
`results` folder and turn on **Open All Computers**.

## Look at the pictures yourself

The **Compare** page shows AZ10 and NotchLC in one viewer. Pick a picture, move the
wipe, zoom in, or stretch the contrast to see banding.

## Good to know

- Everything is measured inside TouchDesigner, with its own NotchLC player and
  encoder. Other media servers were not tested and may differ.
- NotchLC runs at Optimal quality in the speed test, AZ10 at its default, 10.
- NotchLC stores 12-bit brightness, 8-bit color and 8-bit alpha. AZ10 stores
  10 bits of each. TouchDesigner shows NotchLC brightness at 10-bit.
- The pictures are synthetic and difficult. Try your own footage as well.
- The speed clips are short and loop: 5 seconds for AZ10 4:2:2, and 2.5 seconds for
  AZ10 4:4:4 and NotchLC.

To test another size, run this in the kit's folder before the first test:
`tools\make_clips.exe --out clips --size 7680x2160`

## If something goes wrong

- **The plugin does not load:** right-click `Plugins\AZ10MovieInTOP.dll`, choose
  Properties, tick **Unblock** if it is there, and restart TouchDesigner.
- **The clips are not made:** do the same for `tools\make_clips.exe`, and check that
  the drive has 8 GB free.
- **Anything else:** open an issue with the last lines of `compare_log.txt` from
  the results folder. The log holds file paths, so check it before you post it.
