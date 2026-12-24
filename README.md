<p align="center">
  <img src="skyfall-banner.jpg" alt="SKYFALL — cinematic sunset wordmark" width="100%">
</p>

<p align="center">
  <strong>An experimental Xbox GDK compatibility layer for Windows.</strong><br>
  <em>Xbox workloads. PC hardware. One compatibility layer.</em>
</p>

<p align="center">
  <img alt="Status: experimental" src="https://img.shields.io/badge/status-experimental-orange">
  <img alt="Platform: Windows" src="https://img.shields.io/badge/platform-Windows-0078D6">
  <img alt="Graphics backend: Vulkan" src="https://img.shields.io/badge/backend-Vulkan-8A2BE2">
  <img alt="Test host: Intel Iris Xe" src="https://img.shields.io/badge/test%20host-Intel%20Iris%20Xe-0071C5">
</p>

> **Research software — highly experimental.** On 24 December 2026 SKYFALL ran the story's prologue of GTA VI on an Intel Iris Xe laptop, from the menus to a scene the player can walk through with a controller. It is far from finished: scenes are much too dark, some objects are missing or black, and the playable scene has run at roughly 2 to 7 frames per second.

## Overview

SKYFALL explores the compatibility work required to run Xbox GDK title workloads on Windows PC hardware. The project combines executable loading and API compatibility, console memory and resource handling, shader translation, command replay, and PC graphics backends.

The primary research workload is an unpacked Xbox Series X|S build of **Grand Theft Auto VI**. The immediate objective is a faster and more correct picture in the first playable scene.

The working implementation codebase is referred to in engineering notes as `gdkcompat`. **This public repository contains documentation and architecture material; the implementation source tree remains local and is not published here.**

## Architecture

![SKYFALL runtime architecture](skyfall-architecture.svg)

A visual project-progress illustration is available at [skyfall-progress-illustration.png](skyfall-progress-illustration.png). Its percentage graphic is illustrative, not a measured completion metric.

## Latest verified engineering snapshot

**Snapshot date: 24 December 2026.** The evidence is limited to the specific builds and runs on one laptop.

| Area | Latest evidence |
|---|---|
| Host | Intel Core i5-1135G7, Intel Iris Xe (80 EU), 24 GB shared system RAM, Windows 10 |
| Output | 1920 × 1080, with the title in its Series S mode |
| Menus | Start screens, main menu, settings and pause menu work with a controller, at about 19 to 25 fps in the longest run |
| Story | The opening film plays, followed by the first playable scene: walking, talking and dialogue choices work, with subtitles |
| Saving | Local save files work: a story save is written, found again and continued |
| Longest player-driven run | About 16 minutes, ended on request |
| Speed in the story | About 2 to 7 fps, depending on the scene |
| Graphics driver | No loss of the graphics device in the runs of 24 December |

## Known problems

1. **Speed:** the story is too slow for normal play. The main costs are preparing draws and dispatches on one processor core, waiting for results from the graphics chip, and the scene's compute work.
2. **Lighting:** indoor scenes and people are far too dark.
3. **Missing or wrong surfaces:** some faces, hair and clothes are torn, black or missing.
4. **Pause menu:** a large white area appears behind the menu.
5. **Crashes:** two runs on 24 December ended in an access violation, one of them about a second after the film was skipped. The causes are not known yet.
6. **Calls not played yet:** one kind of indirect compute call is recognised but not executed.

## Development roadmap

| Milestone | Scope | State |
|---|---|---|
| M0 | Vulkan host device and backend bring-up | Complete for tested paths |
| M1 | Console GPU address space and resource memory | Works for the title's menus and prologue |
| M2 | Compute and command execution | Runs the title's frames; one kind of indirect call is missing |
| M3 | Shader translation | Covers most programs seen so far; some are still refused or wrong |
| M4 | Graphics execution | Draws the prologue's scenes, including mesh-shader geometry run as compute; faults remain |
| M5 | First correctly composed and presented title frame | Menus and story frames are presented from the title's own frame loop; story scenes are not yet correct |
| M6 | Playable prologue | Reached in a first, slow form; speed and picture are being worked on |

## Engineering principles

- Separate decoding, translation, compilation, pipeline creation, command recording, submission, replay, GPU execution, output validation, rendering and presentation.
- Do not treat synthetic inputs as proof of real title resource behavior.
- Do not treat a descriptor reference as proof that a shader actually reads the resource.
- Do not treat diagnostic intermediate-surface presentation as a correctly composed title back-buffer frame.
- Do not claim console-exact swizzle compatibility when a substitute layout is used.
- Do not silently turn unsupported title calls into successful no-ops.
- Measure performance before optimizing; correctness and reproducibility remain prerequisites.

## Licensing and third-party material

No project license has been selected. Until a license is added, all rights are reserved by the copyright holder; public repository visibility does not grant permission to reuse the code. Do not upload proprietary game binaries, game assets, shader packages, title dumps, or other material you are not authorized to redistribute. External implementation projects used as technical references must not be copied into production without reviewing their license obligations.
