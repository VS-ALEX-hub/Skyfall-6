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
  <img alt="Graphics backends: D3D12 and Vulkan" src="https://img.shields.io/badge/backends-D3D12%20%7C%20Vulkan-8A2BE2">
  <img alt="Test host: Intel Iris Xe" src="https://img.shields.io/badge/test%20host-Intel%20Iris%20Xe-0071C5">
</p>

> **Research software — highly experimental.** SKYFALL is not a complete Xbox emulator. It has not rendered a GTA VI frame and does not claim playable compatibility.

## Overview

SKYFALL explores the compatibility work required to run Xbox GDK title workloads on Windows PC hardware. The project combines executable loading and API compatibility, console memory and resource handling, shader translation, command replay, and PC graphics backends.

The primary research workload is an unpacked Xbox Series X|S build of **Grand Theft Auto VI**. The immediate objective is to execute genuine title-generated GPU work against title-owned resources, then extend that execution into graphics rendering and presentation.

The working implementation codebase is referred to in engineering notes as `gdkcompat`. **This public repository currently contains documentation and architecture material; the implementation source tree has not been published here.**

## Architecture

![SKYFALL runtime architecture](assets/skyfall-architecture.svg)

A more visual project-progress illustration is available at [assets/skyfall-progress-illustration.png](assets/skyfall-progress-illustration.png). Its progress-percentage graphic is illustrative, not a measured completion metric.

## Latest verified engineering snapshot

**Snapshot date: 29 November 2026.** Results below refer to bounded runs and specific tested paths, not universal compatibility claims.

| Area | Latest evidence |
|---|---|
| Build pipeline | Current-source Visual Studio 2022 / MSBuild Release build succeeded; original Ninja build directory preserved |
| Queue/fence and lifter tests | Passed in the reported Release validation run |
| Iris Xe Vulkan GPU regression | 64 / 64 cases passed; 0 skips and 0 reported failures |
| Backend GPU producer-consumer | Two Vulkan dispatches shared a storage buffer; 64 consumer results verified with no host-side copy between dispatches |
| Live title compute | Two PSO 52788 dispatches replayed; 35,937 texels per dispatch matched interpreter output |
| Live title output reads | 0 image loads reported by the two observed PSO 52788 invocations |
| High-GPUVA blocker | A 16-byte raw V# range at `0xdc9601ff0` is outside the current snapshot/import window |
| Graphics evidence | Two rotating 3840 × 2160 RGBA8 presentation surfaces identified; clears and draws recorded but not replayed |
| First GTA VI frame | Not achieved |

### What the compute evidence proves

The selected live title compute workload was replayed through Vulkan on Intel Iris Xe. Two PSO 52788 invocations each wrote 35,937 texels and matched the interpreter's full-grid output. Both reported zero reads from the output image. This is evidence of selected title-originated compute replay and direct output validation, **not** a title-generated producer-consumer chain.

Separately, a synthetic Iris Xe Vulkan regression executes two compute dispatches against the same storage buffer. The producer writes 64 values; the consumer reads them and returns 64 verified results. No host data copy occurs between dispatches. This proves a backend GPU-to-GPU handoff for the synthetic workload, not GTA VI integration.

### Graphics and presentation evidence

The title capture identified two rotating 3840 × 2160 RGBA8 presentation surfaces. The title clears them to black and records repeated three-vertex draws targeting them, associated with PSO 124 and graphics root 23. Those draws remain unreplayed. A separate PSO 127 investigation still has an unresolved VS/PS semantic mismatch. A guarded record-only run reported no frame at `PresentX #512`.

### Shader compiler status

The translator reduced generated HLSL for two difficult FSR programs: `0x8e6e0` to 711,196 bytes and `0x95020` to 732,110 bytes. Bounded DXC attempts still did not produce SPIR-V; a normal `-O3` attempt for `0x8e6e0` reported ID overflow. These are translation-size improvements, not successful pipeline or GPU execution results.

## Current blockers

1. **High GPUVA mapping:** resolve the exact 16-byte raw V# range at `0xdc9601ff0` by identifying its owning address segment, mapping, permissions and lifetime.
2. **Title producer-consumer:** no later title-generated operation has been proven to read output written by an earlier title-generated dispatch.
3. **M2 synchronization:** full title queue/fence ordering, waits and barriers remain incomplete.
4. **M4 graphics execution:** captured graphics draws and PSOs are not yet replayed successfully.
5. **PSO 127 stage semantics:** VS/PS meaning remains unresolved despite stage-span evidence.
6. **FSR compiler scalability:** HLSL output is smaller, but DXC has not completed SPIR-V generation for the two difficult cases.
7. **M5 first frame:** no genuine GTA VI frame has been rendered and presented.

## Development roadmap

| Milestone | Scope | State |
|---|---|---|
| M0 | Vulkan host device | Complete for tested paths |
| M1 | Console GPU address space | Core tested paths work; broader mapping semantics remain |
| M2 | Compute and command execution | Selected dispatch replay works; full live integration incomplete |
| M3 | Production shader translation | Substantial supported subset; compiler and correctness gaps remain |
| M4 | Graphics execution | Incomplete; recorded draws are not replayed |
| M5 | First rendered and presented frame | Not achieved |

See [STATUS](docs/STATUS.md), [ARCHITECTURE](docs/ARCHITECTURE.md), [ROADMAP](docs/ROADMAP.md), and [VALIDATION](docs/VALIDATION.md) for details.

## Host test environment

| Component | Reported environment |
|---|---|
| CPU | Intel Core i5-1135G7 (Tiger Lake) |
| GPU | Intel Iris Xe, 80 EU |
| System memory | 24 GB shared between CPU and integrated GPU |
| Graphics APIs | Direct3D 12 and Vulkan |
| Primary current regression backend | Vulkan on Iris Xe |
| Guarded title execution | 8 GiB Job Object cap; 55-second default smoke test |
| Shader harness | 6 GiB cap |

The 24 GB system RAM figure is not equivalent to dedicated console GDDR6. Iris Xe uses shared system memory and has different bandwidth, scheduling and resource constraints.

## Engineering principles

- Separate decoding, translation, compilation, pipeline creation, command recording, submission, replay, GPU execution, output validation, rendering and presentation.
- Do not treat synthetic inputs as proof of real game synchronization or resource behavior.
- Do not treat a descriptor reference as proof that a shader actually reads the resource.
- Do not silently turn unsupported title calls into successful no-ops.
- Preserve known-good detached replay as a fallback while live integration advances.
- Report limitations alongside every milestone.

## Licensing and third-party material

No project license has been selected. Until a license is added, all rights are reserved by the copyright holder; public repository visibility does not grant permission to reuse the code. Do not upload proprietary game binaries, game assets, shader packages, title dumps, or other material you are not authorized to redistribute. External implementation projects used as technical references must not be copied into production without reviewing their license obligations.
