# Building SKYFALL

You need Windows 10 or 11 (64-bit) and:

- Visual Studio 2022 or its Build Tools, with the C++ tools for x64 and a Windows 11 SDK (10.0.26100)
- CMake 3.24 or newer
- the [Vulkan SDK](https://vulkan.lunarg.com/) (1.4; it sets `VULKAN_SDK`)

Two libraries are not in this repository. Put them here:

| Folder | What |
|---|---|
| `third_party/opus-1.6.1` | the unpacked [Opus 1.6.1](https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz) source |
| `third_party/ffmpeg-8.1-lgpl/ffmpeg-n8.1-latest-win64-lgpl-shared-8.1` | an unpacked FFmpeg 8.1 "win64 lgpl shared" build from [FFmpeg-Builds](https://github.com/BtbN/FFmpeg-Builds) |

Without the FFmpeg folder the sound decoder for XMA cannot be compiled.

## Without the tests

```powershell
cmake --preset m35-vs -DGDK_BUILD_TESTS=OFF
cmake --build --preset m35-vs --config Release --parallel 2
```

The programs are then in `build/m35-vs/Release`. `d3d12x.cpp` is very large: leave a few GB of memory free, and do not raise `--parallel` much.

## With the tests

The tests also need a folder with `dxc.exe`, `dxcompiler.dll` and `dxil.dll` (the Windows SDK's `bin\<version>\x64`) and the D3D12 Agility SDK's folder with `D3D12Core.dll`:

```powershell
scripts\build.ps1 -SdkBin "<Windows SDK>\bin\10.0.26100.0\x64" -AgilityDir "<Agility SDK>\build\native\bin\x64"
```

Some checks need material from the game and are left out of this repository. Their files say so.

## Making the download's folder

Lay the files out like this:

```
SKYFALL.cmd                      from package/
app/start.ps1, app/GdkJob.cs     from package/
app/gdkcompat.exe, gdkhost.exe, gdkrun.dll, gdktls_0.dll to gdktls_7.dll
app/skyfall.ico, skyfall-banner.bmp, skyfall-start.png, update-notes.txt   from config/
app/build.json                   {"name": "own build", "program": "local", "savesBeside": true}
app/ffmpeg/                      avcodec-62.dll, avutil-60.dll, swresample-6.dll
app/tools/Bin/dxcompiler.dll     from the Vulkan SDK (the Windows SDK's cannot make SPIR-V)
```

`app\start.ps1 -DryRun -Game <folder>` then checks everything and starts nothing.

This text was written from the settings of the working build. A build from a fresh copy of this repository has not been tried yet. The BCPack decoder needs a tables file at run time that is not included.
