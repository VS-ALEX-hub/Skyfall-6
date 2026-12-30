# Third-party notices

SKYFALL is under the GNU GPL, version 3 or later (`LICENSE`); its complete source is https://github.com/VS-ALEX-hub/Skyfall-6. The parts below were made by others and keep their own licences. The full texts are in the folder `licenses` (in the repository: `package/licenses`).

## Files in the download

### FFmpeg 8.1: `app/ffmpeg/avcodec-62.dll`, `avutil-60.dll`, `swresample-6.dll`

Copyright (c) the FFmpeg developers. FFmpeg as such is under the GNU Lesser General Public License, version 2.1 or later. **This build was made with `--enable-version3` and is therefore under the LGPL, version 3** (`LGPL-3.0.txt`, which adds to `GPL-3.0.txt`). It is used unchanged and only as separate DLLs, for decoding XMA sound. You may replace the DLLs with your own build of the same version.

- Build: `n8.1.4-6-gb017be31ff-20261208`, "win64 lgpl shared", by the FFmpeg-Builds project
- Source of FFmpeg: https://git.ffmpeg.org/ffmpeg.git, commit `b017be31ff`
- Build scripts, with the versions and sources of the libraries built into the DLLs (dav1d, libaom, libvpx, SVT-AV1, LAME, Opus, Vorbis, openh264, zlib and others): https://github.com/BtbN/FFmpeg-Builds

Those libraries keep their own licences, which are named in that project.

### Opus 1.6.1: built into `gdkrun.dll` and `gdkcompat.exe`

Copyright 2001-2023 Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin, Timothy B. Terriberry, CSIRO, Gregory Maxwell, Mark Borgerding, Erik de Castro Lopo, Mozilla, Amazon. BSD 3-clause licence: `Opus-BSD.txt`. Source: https://opus-codec.org/

### DirectX Shader Compiler: `app/tools/Bin/dxcompiler.dll`

From the Vulkan SDK 1.4.363.1, unchanged. Copyright (c) Microsoft Corporation and the LLVM team, University of Illinois at Urbana-Champaign. University of Illinois/NCSA Open Source License: `DXC-NCSA.txt`. It contains SPIRV-Tools and SPIRV-Headers, copyright (c) The Khronos Group Inc. and others, Apache License 2.0 and MIT. Source: https://github.com/microsoft/DirectXShaderCompiler

## Work under the GPL that SKYFALL follows

- **VIctory** (https://github.com/fxceless/victory-fork, GPL-3.0-or-later): the BCPack texture decoder, `src/hle/xcrdapi/bcpack.cpp` and `bcpack_wide.inl`, follows its `crates/victory-formats/src/bcpack.rs`. Rewritten in C++ and changed.
- **Leonida** (https://github.com/ubiquitarianism/leonida, GPL-3.0-or-later): `xg_tiling` in `src/hle/xg/xg.cpp` follows its `xg_xs.cpp`. Changed.

Facts and ideas from both projects are used in other places too; the comments there name them.

## In the source

These are under the MIT licence (`MIT.txt`):

- **AMD addrlib**: three small tables of texture layouts in `src/hle/xg/xg.cpp`. Copyright (C) 2007-2026 Advanced Micro Devices, Inc.
- **Mesa**: the numbers and names of the graphics chip's instructions in `src/lifter/gfx10_opcodes.inc`, and register field positions. Copyright (c) 2018 Valve Corporation and the Mesa authors.
- **silicon-rans**: the unpacking step of the BCPack decoder follows this hardware model. Copyright (c) Microsoft Corporation.

## Not included

The Vulkan loader and driver, DirectX, GameInput and the other Windows libraries are those of your computer. No library or header of Microsoft's Game Development Kit, no D3D12 Agility SDK and no file of any game is included.

## Names

Grand Theft Auto and Rockstar Games are trademarks of Take-Two Interactive Software, Inc. Xbox, Windows, DirectX and DirectStorage are trademarks of Microsoft Corporation. Vulkan is a trademark of The Khronos Group Inc. Intel and Iris are trademarks of Intel Corporation. SKYFALL is not affiliated with any of them.
