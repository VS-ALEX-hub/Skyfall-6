<p align="center">
  <img src="assets/skyfall-banner.jpg" alt="SKYFALL — cinematic sunset wordmark" width="100%">
</p>

<h1 align="center">SKYFALL</h1>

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

SKYFALL explores the compatibility work required to run Xbox GDK title workloads on Windows PC hardware. The project combines executable loading and API compatibility, console memory and resource handling, shader translation, and PC graphics backends.

The primary research workload is an unpacked Xbox Series X|S build of **Grand Theft Auto VI**. The immediate goal is to execute genuine title-generated GPU work against the title's resources, then extend that execution into graphics rendering.

The current implementation codebase is referred to in engineering notes as `gdkcompat`. This repository currently contains project documentation and branding; the implementation source tree has not yet been published here.

## Latest verified engineering snapshot

**Snapshot date: 28 November 2026.** These are reported results from specific guarded runs, not live telemetry or universal compatibility claims.

| Area | Latest evidence |
|---|---:|
| FSR programs reported GPU bit-exact | 27 / 29 |
| FSR programs exact on WARP, Iris Xe and Vulkan | 20 / 29 |
| GPU harness | 64 Vulkan runs; 0 skips, 0 compile failures, 0 harness failures |
| Direct title-allocation output | 2 successful invocations; 0 differing bytes on CPU verification |
| Imported guest-memory input | 4 validated root-table/raw-V# ranges, 6,928 bytes total |
| Combined guarded run peak Job Object memory | 5.61 GiB |

### First title-originated compute replay

A captured title-generated compute workload was replayed through Vulkan. The reported dispatch was **5 × 5 × 33** and produced a **33 × 33 × 33 RGBA16F** image. The full output image and guest-memory readback matched the project's interpreter exactly for that capture.

A later direct-output path wrote the replayed texels into the title's imported allocation at GPUVA `0xde2b80000`:

| Resource property | Captured value |
|---|---:|
| Format | DXGI format 10 (RGBA16F) |
| Dimensions | 33 × 33 × 33 |
| XG swizzle mode | 5 |
| Row pitch | 320 bytes |
| Allocation size | 512,000 bytes |
| Written texels per invocation | 35,937 |
| CPU verification | 0 differing bytes |

Two sequential invocations wrote to the same imported allocation and both passed byte-for-byte CPU verification. The second invocation began with the first invocation's bytes present, but GPU counters recorded **zero reads and 35,937 writes**. Both invocations used the same shader payload. This is not a verified producer-consumer sequence.

### What this does — and does not — prove

- **Proven for the captured workload:** Vulkan executed a replay of a title-originated compute dispatch and wrote output directly into an imported title allocation.
- **Proven for the tested ranges:** selected imported GPUVA input ranges matched their launch snapshots before and after dispatch.
- **Not proven:** a second title-generated shader or draw reads and consumes the first dispatch's output.
- **Not proven:** the replay is integrated into the complete live title command stream. The replay still uses captured launch information and a bounded supported-resource path.
- **Not achieved:** a GTA VI frame rendered on the host GPU.

The first reported intermediate-register divergence occurs at `v_exp_f32` (ISA offset `0x94`): lane 7, VGPR5 differs by one ULP (`0x3e60001b` versus `0x3e600019`). The captured output image and guest-memory bytes still matched exactly. Intermediate register equivalence remains unresolved.

See [the full status report](docs/STATUS.md), [validation notes](docs/VALIDATION.md), [architecture overview](docs/ARCHITECTURE.md), and [roadmap](docs/ROADMAP.md).

## Implemented areas (tested subsets)

- PE loading, import routing and TLS compatibility
- XMem allocation compatibility
- XG texture layout and address calculations for tested formats and modes
- Console GPU virtual address-space mapping and imported-memory paths for tested ranges
- D3D12 and Vulkan host-device initialization
- Compute shader translation to HLSL and SPIR-V for a supported GFX10 instruction subset
- Wave32 and Wave64 handling in the translator/interpreter
- Tested buffer, image, sampler and atomic operations in compute workloads
- DirectStorage / BCPack compatibility shim
- Silent AcpHal compatibility shim
- Console queue ABI work and command-list recording
- Captured-dispatch Vulkan replay and opt-in direct output into a validated imported title allocation

This is not complete Xbox GDK API coverage. Unsupported calls, unimplemented descriptor cases, and unreplayed graphics commands remain.

## Current blockers

1. **Producer-consumer integration:** no distinct title-generated consumer has been demonstrated. The repeated PSOs examined so far contain identical shader payloads and the second dispatch is store-only.
2. **Graphics command execution:** draw calls, graphics pipeline state, some descriptor encodings, barriers, and title D3D12 synchronization still need implementation/replay.
3. **Live command-chain integration:** direct output is verified, but the output has not yet been shown to feed subsequent title execution without detached replay boundaries.
4. **FSR validation gaps:** three programs remain unresolved in the latest documented baseline; several outputs are weakly exercised by synthetic inputs.
5. **Register differences:** 32 intermediate register values differ in the captured shader trace despite exact observable output for that workload.

## Host test environment

| Component | Reported environment |
|---|---|
| CPU | Intel Core i5-1135G7 (Tiger Lake) |
| GPU | Intel Iris Xe, 80 EU |
| Graphics APIs | Direct3D 12 and Vulkan |
| System memory | 24 GB |
| Guarded title execution | 8 GiB Job Object cap; 55–60 second runs |
| Shader harness | 6 GiB cap |

Exact OS build, graphics driver, Vulkan SDK, and compiler versions should be recorded with each reproducible test run.

## Development roadmap

| Milestone | Scope | State |
|---|---|---|
| M0 | Vulkan host device | Complete for tested paths |
| M1 | Console GPU address space | Complete for tested paths; broader coverage remains |
| M2 | Compute execution | Core and captured dispatch replay work; live integration incomplete |
| M3 | Production shader translation | Substantial supported subset; validation and compiler gaps remain |
| M4 | Graphics execution | Incomplete |
| M5 | First rendered frame | Not achieved |

The detailed next steps are tracked in [ROADMAP.md](docs/ROADMAP.md).

## Engineering principles

- Separate decoding, translation, compilation, pipeline creation, command recording, submission, replay, GPU execution, output validation, and rendering.
- Do not treat synthetic inputs as proof of real game synchronization or resource behavior.
- Do not treat a descriptor reference as proof that a shader actually reads the resource.
- Do not silently turn unsupported title calls into successful no-ops.
- Preserve known-good detached replay as a fallback while live integration advances.
- Keep D3D12 and Vulkan results separate and report limitations alongside milestones.

## Licensing and third-party material

No project license has been selected. Until a license is added, all rights are reserved by the copyright holder; public repository visibility does not grant permission to reuse the code. Do not upload proprietary game binaries, game assets, shader packages, title dumps, or other material you are not authorized to redistribute. External implementation projects used as technical references must not be copied into production without reviewing their license obligations.
