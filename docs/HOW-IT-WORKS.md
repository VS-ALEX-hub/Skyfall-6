# How SKYFALL works

SKYFALL is not an emulator of a whole console. The processor in an Xbox Series console speaks the same language as the one in a PC, so the game's code runs directly. What is missing on a PC is everything around it: the console's system libraries, its memory layout, and its graphics interface. SKYFALL supplies those.

## 1. The loader (`src/loader`, `src/host`)

`gdkhost.exe` is an almost empty process. It loads `gdkrun.dll`, which maps the game's program into memory, applies relocations, gives it its thread-local storage (`gdktls_*.dll`) and connects its imports. Each imported function goes to one of four places: a Windows library, a library that came with the game, a replacement written here, or a stub that logs the call.

In a few places the loader changes the game's code in memory, for example where it uses processor instructions that Intel chips lack, or to shorten how far small things are drawn. The files on the disk are never changed. Each place is checked first. If the code there is not what is expected, nothing is changed.

## 2. The console's libraries (`src/hle`)

- **Memory** (`xmem`): the console shares one memory between processor and graphics. An Iris Xe does too, and SKYFALL uses that.
- **Loading** (`xcrdapi`): the console's fast loading interface, with zlib and BCPack unpacking. The BCPack tables are not part of the project; the program reads them from a file named by `GDK_BCPACK_TABLES`. The BCPack decoder is not in the public source.
- **Textures** (`xg`): where each texel lies in the console's tiled layouts.
- **Sound** (`acphal`): the console's sound chip unpacks XMA and Opus by itself. Here FFmpeg and libopus do it, on helper threads that work ahead.
- **Saves, controller, network**: saves are kept in a local folder and network calls are blocked. Requests for store licences are refused; no licence is made up.

## 3. The graphics translation: BOLIDE (`src/lifter`, `src/hle/d3d12x`, `src/hle/vkhost`)

The game sends finished programs for the console's graphics chip (RDNA2) and lists of commands.

- The **lifter** reads those programs, works out their control flow and data types, and writes HLSL. The DirectX Shader Compiler turns that into SPIR-V for Vulkan. Results are kept on the disk.
- The **replay** reads the command lists, finds which memory each draw and dispatch really uses, and records the same work for Vulkan.
- Mesh shaders are run as compute programs where needed.

## 4. The speed layer: BOLIDE XR

Laptop graphics cannot do the work of a console, so in the low graphics setting (`GDK_PLAY_MODE=1`) some of it is not done:

- things outside the view, or hidden in the last pictures, are not drawn;
- small things end nearer to the camera, and simpler models stand in sooner;
- shadow maps are kept and moved along with the camera;
- ray tracing is replaced by a plain light, and several effects run less often;
- the picture is made at 1024 x 576 and enlarged to 1920 x 1080;
- the **governor** watches how long pictures take while one plays and moves these limits step by step, aiming at 67 ms (15 pictures a second).

Films are left as they are, apart from the inner resolution and the light.

## What it does not do

It holds no game content and no keys, and it decrypts nothing. It does not go online. It is made for one game. It has been tested on one laptop.

## Reading the source

The comments are working notes: dates, run numbers (`exec404`) and measurements from that laptop. Some name documents or tools that are not published, because they hold material from the game. Facts about the console that came from the notes of other projects, such as VIctory and Leonida (both GPL-3), are marked where they are used.

This source is not complete. The BCPack decoder and one function of the texture library (`xg_tiling`) are stubs here, because they are too close to the code of those projects. Checks that need code or data of the game are stubs too.
