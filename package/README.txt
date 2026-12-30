SKYFALL
POWERED BY BOLIDE

Version: BOLIDE XR5 Extreme, {DATE}

An experimental compatibility layer that runs an Xbox Series build of
Grand Theft Auto VI on a Windows PC. It is an early, slow and unfinished
preview, tested on ONE laptop. It can crash or freeze, so save often.

NO GAME CONTENT IS INCLUDED. You need your own copy of the game.
Not affiliated with Rockstar Games, Take-Two Interactive, Microsoft or Xbox.

YOU NEED
- Windows 10 (version 2004) or 11, 64-bit, and a processor with AVX2
- a graphics driver with Vulkan 1.3 (tested only on Intel Iris Xe)
- about 12 GB of free memory: close the browser and other programs
- a controller, connected before you start

START
1. Keep all files together in a short path, such as D:\SKYFALL.
2. Start SKYFALL.cmd.
3. The first time it asks for the folder of your own game copy: the one that
   holds the game's program. To choose another one later, delete
   data\settings.json.

The first picture takes about half a minute, often longer the first time:
shader programs are compiled once and then kept.

ONE FILE IS NOT INCLUDED
Textures in the console's BCPack format need a file of format tables:
data\bcpack-tables.bin. It is not part of this project. Without it those
textures cannot be read, and the game may not get far.

WHERE THINGS ARE
data\saves     your progress. Copy this folder to keep a backup.
data\cache     compiled shader programs. May be deleted; it is made anew.
data\logs      the last three logs. They hold folder names of your computer.
data\settings.json   the game folder, and memoryGB: the most the game may take

CHECK WITHOUT STARTING
In PowerShell, in this folder:
powershell -ExecutionPolicy Bypass -File app\start.ps1 -DryRun

IN THE GAME WINDOW
Alt+F4 or the X ends the game.

LICENCE
SKYFALL is free software under the GNU GPL, version 3 or later (LICENSE), without any warranty.
Source: https://github.com/VS-ALEX-hub/Skyfall-6
Parts made by others: THIRD-PARTY-NOTICES.md and the folder licenses.
