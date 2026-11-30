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

> **Research software — highly experimental.** SKYFALL has executed captured GTA VI title-generated graphics draws on Intel Iris Xe and presented a diagnostic view of the title's intermediate surface through a Vulkan swapchain. The normal title back-buffer composite remains black, and playable compatibility has not been demonstrated.

## Overview

SKYFALL explores the compatibility work required to run Xbox GDK title workloads on Windows PC hardware. The project combines executable loading and API compatibility, console memory and resource handling, shader translation, command replay, and PC graphics backends.

The primary research workload is an unpacked Xbox Series X|S build of **Grand Theft Auto VI**. The immediate objective is to reproduce the title's real rendering path and present its first correctly composed title-generated frame.

The working implementation codebase is referred to in engineering notes as `gdkcompat`. **This public repository contains documentation and architecture material; the implementation source tree remains local and is not published here.**

## Architecture

![SKYFALL runtime architecture](skyfall-architecture.svg)

A visual project-progress illustration is available at [skyfall-progress-illustration.png](skyfall-progress-illustration.png). Its percentage graphic is illustrative, not a measured completion metric.

## Latest verified engineering snapshot

**Snapshot date: 30 November 2026.** The current evidence is limited to the specific builds, captures and tests described below.

| Area | Latest evidence |
|---|---|
| Host | Intel Core i5-1135G7, Intel Iris Xe (80 EU), 24 GB shared system RAM |
| Title execution | Guarded runs reach the title frame loop and `PresentX` |
| Compute | A narrow live title compute workload has been replayed and compared with the interpreter |
| Graphics shaders | A captured GTA VI VS/PS pair executes as a Vulkan graphics pipeline; 1,069 interior pixels compared, worst difference 1/255 (synthetic inputs) |
| First live title draw | PSO 57 background fill executed and matched the interpreter |
| Live content draws | Eight indexed/vector UI draws executed from captured title commands/data; checked pixels matched the interpreter |
| Frame reconstruction | Account-picker UI reconstructed from 11 draws of one captured title frame; ten draws into the intermediate surface matched references |
| Surface writeback | 8,294,400 texels written to the title-owned intermediate-surface allocation; 8,320 sampled texels read back identically |
| Surface layout caveat | Writeback used a bijective non-XOR substitute for `SW_64KB_R_X`; it is not console-bit-exact |
| Diagnostic presentation | 128+ frames presented through an opt-in Vulkan swapchain using the intermediate surface as a diagnostic source |
| Normal back buffer | Still black: PSO 127's composite reads an empty descriptor source at CPU heap index 690 |
| Playable compatibility | Not demonstrated |

### What the current presentation result means

The opt-in presenter opens a separate 1280 × 720 SKYFALL window and presents an image at `PresentX`. Selecting `GDK_PRESENT_SOURCE=intermediate` displays the live account-picker image reconstructed from the title's draws. The normal title back buffer remains black because PSO 127's composite has an unresolved slot-0 constant-buffer descriptor. Therefore this is **diagnostic presentation of the intermediate source**, not yet a correctly composed frame from the title's normal presentation back buffer.

The fast replay and presentation paths are opt-in. The fast path currently allocates buffers, copies snapshots and waits for the GPU per draw; performance optimization and sustained gameplay have not been established.

## Current blockers

1. **Device slot 55 / descriptor creation:** resource ID `0x11A` resolves to CPU descriptor-heap index 690, whose source descriptor is all zeros. Slot 55 is a leading suspect for the missing creation path, but its responsibility is not yet proven.
2. **PSO 127 composite:** the missing slot-0 descriptor prevents the normal title back buffer from being correctly composed.
3. **Console-exact surface layout:** the intermediate writeback used a non-XOR substitute because the console pipe configuration needed for `SW_64KB_R_X` has not been recovered.
4. **Sustained frame execution:** 128+ diagnostic frames were presented, but stable gameplay and long-duration correctness have not been demonstrated.
5. **Performance:** the fast path still performs per-draw allocation, snapshot copying and GPU waits. It needs timing instrumentation and measured optimization.

## Development roadmap

| Milestone | Scope | State |
|---|---|---|
| M0 | Vulkan host device and backend bring-up | Complete for tested paths |
| M1 | Console GPU address space and resource memory | Core tested paths work; broader mapping semantics remain |
| M2 | Compute and command execution | Narrow live title compute replay works; full integration incomplete |
| M3 | Shader translation | Substantial compute and initial graphics subset; semantic and compiler gaps remain |
| M4 | Graphics execution | Live title-generated draws execute; broader correctness and state coverage remain |
| M5 | First correctly composed and presented title frame | Diagnostic intermediate presentation works; normal title back buffer is still black |

## Detailed engineering report

See [M4 live graphics and M5 diagnostic presentation — 30 November 2026](docs/M4-M5-live-graphics-presentation-2026-11-30.md) for the draw evidence, blend-state findings, surface-writeback caveat, diagnostic swapchain behavior, validation results and next blockers.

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
