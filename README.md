<p align="center">
  <img src="skyfall-banner.png" alt="SKYFALL" width="100%">
</p>

<p align="center">
  <strong>An experimental compatibility layer: runs an Xbox Series build of Grand Theft Auto VI on a Windows PC through Vulkan.</strong>
</p>

<p align="center">
  <img alt="Status: early preview" src="https://img.shields.io/badge/status-early%20preview-orange">
  <img alt="Platform: Windows x64" src="https://img.shields.io/badge/platform-Windows%20x64-0078D6">
  <img alt="Graphics: Vulkan 1.3 or newer" src="https://img.shields.io/badge/graphics-Vulkan%201.3%2B-8A2BE2">
</p>

> **This is an early, slow and unfinished preview.** It can crash or freeze, so save often. It has been tested on **one** laptop.
>
> **No game content is included.** You need your own copy of the game. Please do not ask here where to get one.
>
> SKYFALL is a private hobby project. It is **not affiliated with, endorsed by or connected to** Rockstar Games, Take-Two Interactive, Microsoft or Xbox. Their names and marks belong to them and are used only to say what the software works with.

## Download

**[SKYFALL.zip](download/SKYFALL.zip)** (<!--size-->58 MB<!---->, <!--date-->2026-12-30<!---->)

SHA-256: <!--sha256-->`11d1415170ceeb3443ff3bf6230e0889fbebf81a113479ec34eba9c997301df5`

1. Unpack the zip into a short path, such as `D:\SKYFALL`.
2. Connect your controller, then start `SKYFALL.cmd`.
3. The first time it asks for the folder of your own game copy. It remembers the answer.

<!--saves-->Saves, logs and settings stay in the folder `data` beside the program.<!----> To go back to nothing, delete the folder.

The programs are not signed, so Windows may warn you. Compare the SHA-256 first: `Get-FileHash <zip>` in PowerShell.

**One file is not included:** textures in the console's *BCPack* format need a file of format tables, `data\bcpack-tables.bin`. It is not part of this project. Without it those textures cannot be read, and the game may not get far.

### What you need

| | |
|---|---|
| Windows | 10 (version 2004) or 11, 64-bit |
| Processor | with AVX2; tested on a Core i5-1135G7 |
| Graphics | a chip and driver with Vulkan 1.3 or newer; tested only on Intel Iris Xe |
| Memory | about 12 GB **free** when you start; tested with 24 GB in all |
| Game | your own copy, unpacked and readable |

## What is new

<sub>Version: BOLIDE XR5 Extreme</sub>

- **A governor.** While you play, it aims for 15 pictures a second. When a picture takes too long it leaves out shadows, small things and far things, and brings them back when there is room.
- **Fewer effects while you play.** Films keep their look.
- **Only what is in view is drawn.** Things behind you, beside you or hidden behind others are left out.
- **Shadows are kept** from one picture to the next instead of being drawn anew each time.
- **Sound repaired.** Helper threads unpack it ahead of time, so it no longer breaks up in busy scenes on the tested laptop.

### BOLIDE XR

BOLIDE is the engine that translates the game's graphics. BOLIDE XR is its layer for speed and sharpness. It decides what need not be drawn, reuses what has not changed, and enlarges the picture from 1024 x 576 to 1920 x 1080 with an upscaler of its own. In the low graphics setting you see its cuts. The picture is not the game's own full picture.

## How fast is it?

Honest numbers, measured on one laptop: Core i5-1135G7 with Iris Xe, 24 GB, low graphics, 576p inside, 1080p out.

| Part | Pictures a second |
|---|---|
| Opening film | 5.8 to 6.4 |
| Played part, from the prison to the end of the first chase | 7.3 on average (6.7 before XR5) |
| The slowest minute of it | 4.7 |
| Boat missions | 4 to 10 |

The 15 of the governor is its **aim**, not what this laptop reaches. The first time in each place is slower, because shader programs are compiled once and then kept.

## Known limits

- The world looks bare while you play: few shadows, and things are missing in the distance.
- Some models and signs load late.
- It is an early preview that can crash or freeze. Save often.
- Only one kind of graphics chip has been tried. Others may show a wrong picture or none.
- No online play. The layer blocks the game's network calls and claims no licences.

## How it works

![How SKYFALL works](skyfall-architecture.svg)

More in [docs/HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md). To build it yourself, see [docs/BUILD.md](docs/BUILD.md).

## Licence

SKYFALL is free software under the **GNU General Public License, version 3 or later** ([LICENSE](LICENSE)). You may use, change and share it; whoever shares it passes on the source under the same licence. It comes without any warranty. It contains work that follows **VIctory** and **Leonida**, both GPL-3.0-or-later: thank you. Parts made by others: [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Please do not post game files, shader dumps, memory dumps, keys or links to them in issues. See [CONTRIBUTING.md](CONTRIBUTING.md).
