#pragma once
#include <span>
#include <memory>
#include <functional>
#include <map>
#include <set>
// Translator v0 and its CPU reference interpreter.
//
// Scope: wave32 or wave64 (Layout::wave64) thread groups of N x 1 x 1 threads (one or more console waves; multi-wave
// scheduling below, at Layout), the instruction subset in gfx10_sem.cpp, scalar control flow of
// any shape.  Design:
//   * control flow: a state machine, one `case` per basic block inside a loop with an
//     iteration cap; console branches are wave-uniform, so every lane takes the same path;
//   * EXEC / VCC: exact 32-bit lane masks built with a group-shared ballot (atomic OR between
//     barriers), so the result does not depend on the host's wave width (16 on Iris Xe, 4 on
//     WARP); VALU writes happen only where the lane's EXEC bit is set;
//   * SGPRs are kept in every lane (they evolve identically).
// Memory (increment 2): SMEM s_load / s_buffer_load, MUBUF buffer_load / buffer_store (dword
// x1..x4) and DS reads/writes (b32/b64/b128, read2/write2_b32). Guest memory is a flat test
// image: a 64-bit guest address or a descriptor base is a byte offset into Launch::memory (high
// bits must be zero). Range rules (both back ends, see docs/lifter.md):
//   * any access outside the image reads 0 / is dropped; addresses are dword-aligned (low 2 bits
//     ignored);
//   * buffer descriptors: OOB_SELECT (dword3[29:28]) 0 = index < num_records && offset < stride,
//     1 = index < num_records, 2 = no check, 3 = offset < num_records (offset = VGPR offset +
//     instruction offset + 4k, SOFFSET excluded); s_buffer_load: offset < num_records (x stride, if any);
//   * LDS: kLdsBytes, zeroed at start; out-of-range reads 0, writes dropped.
// The HLSL puts a group barrier after every memory instruction, so lanes that live in different
// host waves see each other's stores in program order, as lanes of one console wave do.
// Both the interpreter and the HLSL end with a register dump per lane (kDump* below) so the
// two can be compared bit for bit.

#include "lifter/gfx10_cfg.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace gdk::lifter::gfx10 {

inline constexpr uint32_t kWaveLanes = 32;
inline constexpr uint32_t kDumpSgprs = 32;  // s0..s31
inline constexpr uint32_t kDumpVgprs = 20;  // v0..v19
inline constexpr uint32_t kDumpPerLane = kDumpSgprs + 3 + kDumpVgprs;  // + vcc, exec, scc
inline constexpr uint32_t kMaxSteps = 100000;                          // per lane / loop cap
inline constexpr uint32_t kLdsBytes = 16384;  // v0: fixed; later from COMPUTE_PGM_RSRC2.LDS_SIZE

// Multi-wave groups (increment 10): a group of `threads` x 1 x 1 is threads / 32 console wave32
// waves sharing LDS; s_barrier waits until every wave that has not ended reaches a barrier.
//   * interpreter: each wave runs until it reaches s_barrier or s_endpgm, then the next one;
//     when none can run, the waiting ones are released together;
//   * HLSL: the host group runs in rounds. Each round the group picks one case uniformly (the
//     smallest case any runnable wave is at) and every thread executes it; only the waves at
//     that case (`run`) change state. So every group barrier (memory ops, ballots, lane reads)
//     is reached by every thread, however the console waves diverge. s_barrier becomes a wait
//     state (pc | 0x80000000) that the round scheduler releases.
// Results match the interpreter for programs whose waves communicate only across barriers
// (data-race free): any schedule of such waves gives the same result.
inline constexpr uint32_t kMaxGroupThreads = 1024;
inline constexpr uint32_t kMaxHostLdsBytes = 28 * 1024;  // host groupshared left for the LDS (32 KiB on Iris Xe)

// Shader stage (M4). compute: the group / wave model above. vertex / pixel: the console's legacy
// VS and PS (exports through `exp`, attributes through `v_interp`), translated to a host vertex or
// pixel shader in which each host invocation runs ONE console lane. That is exact only for
// programs with no cross-lane dependence, so those stages refuse cross-lane instructions (DPP,
// permlane, swizzle, readlane / writelane / readfirstlane, mbcnt, bcnt, LDS) and every
// lane-dependent branch (s_cbranch_*: v1 takes straight-line programs only). The interpreter runs
// them as real 32-lane waves, so interpreter == GPU is a check of that rule too.
//   vertex: v0 = the vertex index (without base vertex; the console passes that in an SGPR); POS0
//           (exp target 12) -> SV_Position, PARAMn (32 + n) -> TEXCOORDn.
//   pixel:  v0 / v1 = the PERSP_CENTER I / J, consumed only by v_interp_p1 / _p2 pairs, which
//           read attribute n (TEXCOORDn, the host's perspective interpolation) whole; MRT0
//           (target 0, compressed f16 pairs or four f32) -> SV_Target0. Implicit-LOD
//           image_sample uses the host's derivatives (the interpreter takes LOD 0, exact only for
//           single-level textures).
enum class Stage : uint8_t { compute, vertex, pixel };
inline constexpr uint32_t kMaxAttributes = 32;
inline constexpr uint32_t kFlatCopyBase = 16;  // flat copies of mixed attributes: TEXCOORD16 + k (k < 16)

// Which SGPRs the hardware preloads (COMPUTE_PGM_RSRC2): s0..s(user_sgprs-1) = user data, then
// one SGPR per enabled thread-group id (X, Y, Z in that order).
constexpr uint32_t kMaxWindows = 64;  // (2026-12-15) was 8: 360k of 904k story dispatches needed 9..40+ (device: 200 storage buffers per stage)
constexpr uint32_t kPositionInputs = 0x9F82;  // the Layout::ps_input_ena bits the back end supplies
// (2026-12-24) FRONT_FACE, behind the position's floats and before the packed position: +1.0 for a front face, -1.0 for a back one (SPI_BARYC_CNTL's
// FRONT_FACE_ALL_BITS is clear in every pipeline seen). The title's two-sided materials (0x9802) multiply their normal by it.
constexpr uint32_t kFrontFace = 0x1000;
// Not one of the register's bits: the depth and stencil tests come before the program (DB_SHADER_CONTROL's DEPTH_BEFORE_SHADER, HLSL's earlydepthstencil):
// what a hidden pixel would store in memory is not stored, and it is not shaded at all. 20 of 110 of the title's pipelines ask for it.
constexpr uint32_t kEarlyDepth = 0x10000000;
// (2026-12-24) A program without interpolants is started with the one register of LINE_STIPPLE_TEX in front of the position instead of the two of PERSP_CENTER:
// 0x8080 (the packed position in v1) in 396 of 1,101 pipelines of the title. It read as 0: every light was marked in the corner cell only.
constexpr bool inputs_supplied(uint32_t ena) { return (ena & 0x82u) && !(ena & 0xFFFFu & ~kPositionInputs); }
constexpr uint32_t inputs_before_position(uint32_t ena) { return (ena & 2u) + ((ena >> 7) & 1u); }
// (2026-12-22) s_getpc_b64: programs find the constant tables stored behind their code through the program counter. The
// translated program carries those words (Program::tail) and sees its code at this address; no title buffer is there.
inline constexpr uint32_t kCodeBase = 0xC0DE0000u;    // address bits [31:0] of byte 0 of the original program
inline constexpr uint32_t kCodeSegment = 0xC0DEu;     // address bits [47:32] with Layout::segment_windows (0 otherwise)
inline constexpr uint32_t kMaxTailWords = 4096;
std::string not_understood(const Program& p);  // (2026-12-25) the instructions the decoder has no meaning for, with their number; empty when there are none (surveys)

struct Layout {
  uint32_t user_sgprs = 16;
  bool tgid[3] = {false, false, false};
  // fp32 denormal mode (COMPUTE_PGM_RSRC1 FLOAT_MODE [19:12], its FP32 denorm bits [17:16]):
  // true = 0, denormal fp32 inputs and results of float operations are flushed to +-0 (the
  // hardware's mode for every Xbox-compiled program whose RSRC1 is readable: FSR's 29 programs,
  // FLOAT_MODE 0xC0); false = 3, preserved. Both back ends follow it: the interpreter flushes,
  // and the HLSL must be compiled with DXC `-denorm ftz` / `-denorm preserve`
  // (dxc_denorm_mode()). fp16 / fp64 denormals are always preserved (0xC0's upper bits).
  bool fp32_denorm_flush = true;
  // (Below the fields that callers initialise by position.)
  uint32_t threads = kWaveLanes;   // group size along X (a multiple of the wave size; Y = Z = 1)
  uint32_t lds_bytes = kLdsBytes;  // max(kLdsBytes, RSRC2 LDS_SIZE [23:15] x 512 bytes); the executor sets the true size (0: none)
  // Wave64 (increment 11): 64 lanes per console wave; EXEC, VCC and lane masks are SGPR pairs
  // (lo, hi). The dump's EXEC / VCC slots hold the half the lane belongs to.
  bool wave64 = false;
  // (2026-12-15) a group smaller than a wave (pad_small_group): `threads` is then one wave and only the first
  // `active_threads` lanes start in EXEC, as the hardware launches it (0 = every lane)
  uint32_t active_threads = 0;
  // Step cap per wave (interpreter: instructions; HLSL: rounds of cases, x3). Bounded spin-waits
  // (FSR's wave64 programs poll a flag up to 65536 times) need more than the default.
  uint32_t step_limit = kMaxSteps;
  // Console workgroup shape. x == 0 preserves the legacy `{threads, 1, 1}` layout.
  // The product must equal `threads`, which remains the flattened group size.
  std::array<uint32_t, 3> thread_shape = {0, 1, 1};
  Stage stage = Stage::compute;
  // Fast graphics replay: exact FMAs (fma_bits, a shared software subroutine) are emitted inline
  // as the host's mad(), with fp32 denormal flushing on the operands and result. Not bit-exact
  // (fused vs unfused rounding: up to 1 ulp of f32); the interpreter and the tests keep the exact
  // path. Off by default.
  bool fast_fma = false;
  // Mixed interpolation (an attribute whose components are read both interpolated, v_interp_p1 /
  // p2, and flat, v_interp_mov P0): bit k = attribute k also travels as a flat copy at
  // TEXCOORD(kFlatCopyBase + k). The pixel stage finds its mixed attributes itself
  // (mixed_interp_attributes) and reads their flat components from the copy; the vertex stage
  // exports the copies named here (the host sets it from the pixel program).
  uint32_t flat_copy_mask = 0;
  // (2026-12-15) vertex stage: attributes the pixel stage reads as f16 halves (half_interp_attributes): exported as the low
  // halves in p{k} and the high halves in g{k} (TEXCOORD16 + k), each as floats the host interpolates. By parameter: with attr_remap the host moves the bits.
  uint32_t half_copy_mask = 0;
  // Pixel stage: the vertex parameter (TEXCOORDn) that pixel attribute k reads. The console numbers
  // only the inputs a pixel program reads and links them to the vertex outputs by SPI_PS_INPUT_CNTL;
  // the host takes the link from the containers' signatures (2026-12-09: the Brightness logo's pixel
  // program reads TEXCOORD0 as attribute 0, the vertex program exports COLOR0, TEXCOORD0 as
  // parameters 0, 1). attr_remap false: attribute k reads parameter k.
  bool attr_remap = false;
  // Pixel stage: SPI_PS_INPUT_ENA (2026-12-09), which input VGPRs the hardware preloads, allocated in bit
  // order: PERSP_SAMPLE (2), PERSP_CENTER (2), PERSP_CENTROID (2), PERSP_PULL_MODEL (3), LINEAR_SAMPLE (2),
  // LINEAR_CENTER (2), LINEAR_CENTROID (2), LINE_STIPPLE, POS_X, POS_Y, POS_Z, POS_W, FRONT_FACE, ANCILLARY,
  // SAMPLE_COVERAGE, POS_FIXED_PT. 0: not known (v0 / v1 = PERSP_CENTER only, as before). Supported:
  // PERSP_CENTER or LINE_STIPPLE with any of POS_X / POS_Y / POS_Z / POS_W / FRONT_FACE / POS_FIXED_PT (kPositionInputs); others leave the old layout.
  uint32_t ps_input_ena = 0;
  // (2026-12-16) Pixel stage: bit k set when render target k has an integer format (R32G32_UINT, ...). Its export
  // is the VGPR bits as they are (uint4 : SV_Target<k>, never through float, which could flush small integers as
  // denormals); a compressed export gives the two 16-bit halves of each VGPR as integers.
  uint32_t uint_targets = 0;
  // (2026-12-22) Pixel stage: the blend state reads a second source colour (SRC1 factors), so MRT1's export is not render target 1 but
  // the second blend input of target 0 (Vulkan location 0, index 1).
  bool dual_source = false;
  // (2026-12-22) Pixel stage: the host can order overlapping invocations of one pixel (VK_EXT_fragment_shader_interlock), which a
  // 64-bit image maximum at the pixel's own position needs. false: such programs are refused.
  bool pixel_interlock = false;
  // (2026-12-16) rows of the T# -> image table and half the length of each image binding array (2 per row): kMaxImages for
  // draws; the compute executor uses kMaxComputeImages for image programs (bindless ones bind every host surface by key).
  uint32_t max_images = 16;
  // (2026-12-22) rows of the T# table for SAMPLED images (bindings 50 / 51 / 53), 0 = max_images: the story's material draws read
  // ~85 textures and only 16 bound (exec215). Storage / typed-load arrays stay at 2 * max_images (each row past max_images gets
  // storage index 0 from the host), so a draw's descriptor set grows by the sampled arrays only (the driver's budget).
  uint32_t sampled_images = 0;
  uint32_t table_rows() const { return sampled_images > max_images ? sampled_images : max_images; }
  std::array<uint8_t, 32> attr_param{};
  // Fast graphics replay: the f16 <-> f32 helpers use the host's conversions (f16tof32 for
  // h2f_bits, f32tof16 for f2h_rne, round to nearest even) instead of the integer twins. Measured
  // on the glyph pixel program: 2.78 -> 0.90 ms per 3840 x 2160 draw (floor 0.89). Validated by
  // lifter_gpu_test --f16-native (all 65,536 halves decoded; the encode on a dense sweep with
  // every halfway case). f2h_rtz: see fast_f16_rtz. Off by default
  // in the lifter; the fast replay turns it on (GDK_REPLAY_EXACT_F16=1 turns it off).
  bool fast_f16 = false;
  // (2026-12-14) v_rcp_f32 / v_rcp_iflag_f32 / v_rcp_f16 through the host's 1/x instead of the exact helper (a
  // 49-step long division per call: ~13 ms per draw for one story pipeline on Iris Xe). The hardware's v_rcp_f32 is
  // itself approximate (1 ULP), so drawing is unaffected; the bit-exact helper stays for compute and the tests.
  bool fast_rcp = false;
  // (2026-12-14, compute executor) Memory through up to kMaxWindows bound 1 GiB windows of the console GPU address
  // space (the gpuva segments; this device's maxStorageBufferRange is 1 GiB) instead of one flat snapshot buffer: every
  // access carries its address's high bits (the V# base's [47:32], or the pointer's upper SGPR) in g_hi, and finds its
  // window through a 1024-entry table indexed by (hi << 2) | (lo >> 30). Descriptors above 4 GiB are no longer refused.
  // Vulkan only (-D GDK_VULKAN): the host binds the windows at binding 90 (RWByteAddressBuffer[kMaxWindows], each a 1 GiB
  // range of a gpuva segment) and the table at binding 91 (StructuredBuffer<int>, -1 = no window). Off by default: nothing emits
  // differently. A 32-bit address that carries past its window is not followed (rare: a buffer crossing a 1 GiB line).
  bool segment_windows = false;
  // (2026-12-15) segment_windows only: the windows are globallycoherent (default). false (GDK_EXEC_NONCOHERENT=1,
  // experiment): cached loads; only safe when no group reads what another group of the same dispatch writes.
  bool coherent_windows = true;
  // (2026-12-15) compute, wave32, threads a multiple of 32: each console wave is one host subgroup of exactly 32 lanes
  // with host lane = console lane (the host requires subgroup size 32 with full subgroups and verified the lane
  // mapping on this device with a probe dispatch). ballot / lane_read then use wave intrinsics instead of groupshared
  // memory and three / two group barriers each. Wave64 programs (two host subgroups per console wave): each half's
  // ballot / shuffle natively, the halves swapped through double-buffered groupshared with one barrier.
  bool native_wave32 = false;
  // With fast_f16: f2h_rtz (v_cvt_pkrtz_f16_f32 and the other round-toward-zero packs) also from
  // the host conversion, corrected to round toward zero: h = f32tof16(x) (round to nearest even,
  // shown exact by --f16-native), then one step toward zero when |f16tof32(h)| > |x| (NaN: the
  // host's quiet NaN, as fast_f16's encode). Text: host_f16_rtz_hlsl(). Validated by
  // lifter_gpu_test --f16-native (the same sweep against the integer f2h(x, true)).
  bool fast_f16_rtz = false;
  // Scalar loads (s_load / s_buffer_load, 4+ dwords) in groups of four: one range check for the
  // group (mem_ld4 / sbuf_ld4), plain loads when the whole group is in range, the per-dword rule
  // otherwise. The same values as the per-dword form by construction (see mem_ld4); measured on
  // PSO 131. The fast replay's default (GDK_REPLAY_PERDWORD_LOADS=1 turns it off).
  bool grouped_loads = false;
  // Graphics programs whose control flow is acyclic (every branch forward, no shared-FMA call):
  // the case-dispatch loop replaced by one pass over the blocks in program order, each
  // `[branch] if (pc == N) do { ... } while (false);`. A block runs exactly when control reaches it
  // (its predecessors come earlier and set pc), so the result is the loop's. Measured on PSO 131.
  // The fast replay's default (GDK_REPLAY_DISPATCH_LOOP=1 turns it off).
  bool sequential_blocks = false;
  // (2026-12-22, speed) Compute: no barrier after a memory load; one before and one after every store / atomic instead. The barrier
  // after a load only keeps a faster lane's LATER store from overtaking a slower lane's load, which the one before the store does;
  // loads need no order among themselves. Off: a barrier after every access.
  bool store_barriers = false;
  // (2026-12-23, speed) Compute. The register dump of group 0 at the end (g_dump), which only the differential tests read: it keeps 55
  // registers alive to the last instruction (pso 51898: 104 -> 60 ms without it).
  bool state_dump = true;
  // (2026-12-23, speed) Compute, several console waves per host group that cannot be split: they walk through the blocks together (wave_plan)
  // instead of in the scheduler's rounds, a barrier and a vote per block. Needs sequential_blocks.
  bool in_step = false;
  // The program was compiled from HLSL, whose group barriers are only defined where all threads of the group reach them together: in_step may
  // then put an s_barrier in order that stands behind a branch it cannot prove uniform. Off: such a program keeps the scheduler.
  bool barriers_meet = false;
  // (2026-12-23, speed) Compute: one barrier in front of an access that may meet an earlier one of another lane (barrier_plan), instead of
  // barriers around every store and behind every shared-memory access. Replaces store_barriers where it applies.
  bool lean_barriers = false;
  // Image instructions look up their T# in the bound-texture table with tex_find_e(key, e), which
  // returns the matching row itself, instead of tex_find(key) followed by a second, dependent load
  // of g_tex[ent]. Same values by construction: e is the first row whose key matches (zero when
  // none does), exactly the row the two-step form reloads. Measured on PSO 131 (bench-video:
  // 10.9 -> 8.2 ms at 3840 x 2160, image byte-identical). Opt-in (GDK_REPLAY_FUSED_TEX_FIND=1);
  // GDK_TEST_FUSED_TEX_FIND=1 forces it for every translation (tests).
  bool fused_tex_find = false;
  // (2026-12-21) T# rows found through a hash index instead of a linear scan of up to max_images rows: the host writes
  // kTexHashSlots slots (row + 1, 0 = empty) right after the max_images rows of g_tex (tex_hash_build), and each lookup
  // probes at most kTexHashProbes slots, falling back to the scan only when that window is full. Measured cost of such a
  // lookup on Xe-LP (Leonida notes, descriptor_lookup_intel.md): ~263 us per million uniform hits. Replay paths only (the
  // harnesses' tables have no index).
  bool hashed_tex_find = false;
  // (2026-12-22) Compute, several console waves per group, no s_barrier and no LDS (wave_split_eligible): each console wave runs
  // as its own host group of one wave (numthreads(WL)), with the console group id and local index rebuilt from the host group
  // id (x / waves, wave = x % waves); the host dispatches waves() times as many groups in x. The waves then run independently
  // instead of in lockstep rounds with a group barrier per step (the multi-wave scheduler).
  bool wave_split = false;
  // (2026-12-22) A mesh program as compute (stage compute; hosts without mesh shaders). Every title mesh program is wave64,
  // 128 x 1 x 1, at most 128 vertices / 128 triangles, and none uses LDS storage, so its two waves run as separate host groups of 64
  // (as wave_split: dispatch 2 x groups in x). v5 = (group + g_user[4].w) * 128 + lane index, s3 = wave << 24, user data from s16
  // (g_user dwords 0..15); g_user[4] = {output byte base, 0, 0, first group}. Thread t exports vertex t and primitive t; each group
  // writes its slot of g_ms_out (binding 93): {vertices, primitives, 0, 0}, kMeshVerts vertices of 1 + mesh_clips + attributes
  // float4s (position, clip distances, parameters), kMeshPrims packed primitives (9-bit indices at 0, 10, 20; bit 31 = null).
  // The reader applies the counts and clamps the indices (mesh_pull_vs).
  bool mesh = false;
  uint32_t mesh_clips = 0;  // filled by the emitter: position exports past pos0 (EmitResult::mesh_clips)
  // Pixel stage: the k-th image instruction (program order, k < kTexHintSites) first tries the table
  // row hinted for it in HostData (g_tex_hint0/1, 4 bits per site) and takes it when the host
  // declares the table's keys unique (g_tex_flags bit 0), the row is inside the searched range and
  // its key matches; otherwise the exact first-match search (tex_find_e). With unique keys a match
  // is the only match, so the result is the search's. The replay sets the hints from the T#s the
  // sites read (image_site_offsets). Opt-in (GDK_REPLAY_TEX_ROW_HINTS=1); M22 follow-up.
  bool tex_row_hints = false;
  bool brief_votes = false;  // (2026-12-26, speed; the lean form) the shorter exchange between the host subgroups of a wave (LeanEmitter::wave_helpers)
  bool renewed = false;      // (2026-12-26; the lean form of compute programs) its text by the newest rules (lean_renewed); false: the text it had, to the letter
  bool own_walks = false;    // (2026-12-26, speed; the lean form) loops through ray-tracing trees go without exchanges: every thread follows its own ray (LeanEmitter::find_walks)
  uint32_t wave_lanes() const { return wave64 ? 64u : kWaveLanes; }
  uint32_t waves() const { return threads / wave_lanes(); }
  uint32_t lanes() const { return threads; }  // dump lanes: every thread of the group
};
Layout layout_from_rsrc2(uint32_t rsrc2);
// RSRC1 + RSRC2. rsrc1 = 0 (the game's XDAT form, whose RSRC1 is not located) reads as FLOAT_MODE
// 0, which flushes fp32 denormals: the same as the inferred platform default 0xC0.
Layout layout_from_rsrc(uint32_t rsrc1, uint32_t rsrc2);
// DXC arguments for translated code: `-denorm` per the layout's mode, and `-Gis` (IEEE
// strictness). Without -Gis DXC applies fast-math and folds, for instance, x + 0.0 to x, which
// skips the hardware's denormal flush (measured on Iris Xe and WARP) and is not IEEE-exact for
// -0 either.
inline std::array<const wchar_t*, 3> dxc_args(const Layout& l) {
  return {L"-denorm", l.fp32_denorm_flush ? L"ftz" : L"preserve", L"-Gis"};
}

// Images (increment 6, step 1): image_load / image_store on 2D textures, mip 0. A texture is a
// host resource the runtime layer registered under its T# word 0 (base address >> 8); the
// translated shader finds it in a table (HLSL: t0, entries {key, heap index of its UAV, flags,
// 0}; b1.y = entry count) and uses SM 6.6 ResourceDescriptorHeap. Rules, both back ends:
//   * size from the T# (WIDTH word1[31:30] | word2[11:0] << 2, HEIGHT word2[27:14], both minus
//     one); a texel outside it, or a T# not in the table, reads 0 and is not written;
//   * loads return the texture's components with the host's defaults (absent: 0, W: 1), then
//     T# DST_SEL (word3 [11:0]), then dmask packs them into consecutive VGPRs;
//   * stores write the dmask components in order, the others 0; DST_SEL is not applied;
//   * conversion is the host's: UNORM loads divide exactly (round to nearest), stores clamp and
//     round to nearest even (see format_in_host / format_out).
// T# TYPE and SW_MODE are not checked (the host texture defines the layout).
// A16 / D16 (word1 bits 30 / 31) on image_load / image_store: A16 coordinates are 16-bit, x and y
// in the low and high halves of VADDR, z / slice in the low half of VADDR + 1. D16 data is 16 bits
// a component, packed two to a VGPR from the low half; with an odd count the last VGPR's high half
// is kept (Leonida, measured). Loads narrow float / normalized components to f16 (round to
// nearest even, from the host's f32: up to 1 ulp off the hardware's single rounding for a few
// UNORM16 / SNORM16 values) and integers to their low 16 bits; stores widen f16 to f32 and
// integers by zero (UINT) or sign (SINT) extension. The image table's flags bit 4 marks SINT.
// image_atomic_add (dmask 1): a 32-bit add on the texel of a single-channel 32-bit integer texture
// (table flags bit 5); other textures, and texels outside the image, are not changed and return 0.
// GLC (word0 bit 13) returns the old value.
// 3D (DIM 2: x, y, z) and 2D arrays (DIM 5: x, y, slice) too: the depth / last slice is T# word4
// DEPTH [12:0] (+1); BASE_ARRAY (word4 [28:16]) must be 0 (otherwise the access reads 0 and is
// not written). The instruction's DIM fixes the host view type, so a texture of another kind
// counts as not registered.
enum class ImageKind : uint32_t { tex2d = 0, tex3d = 1, array2d = 2 };
struct Image {
  uint32_t key = 0;     // T# word 0
  uint32_t format = 0;  // GFX10_FORMAT of the host texture (the harness picks the DXGI twin)
  uint32_t width = 0, height = 0;
  std::vector<uint32_t> texels;  // width * height * depth * 4 raw component values
  uint32_t depth = 1;            // 3D depth or array slices
  ImageKind kind = ImageKind::tex2d;
};
inline constexpr uint32_t kMeshVerts = 128, kMeshPrims = 128;
inline uint32_t mesh_vertex_bytes(uint32_t clips, uint32_t attributes) { return 16 * (1 + clips + attributes); }
inline uint32_t mesh_slot_bytes(uint32_t clips, uint32_t attributes) { return 16 + kMeshVerts * mesh_vertex_bytes(clips, attributes) + kMeshPrims * 4; }
// The vertex stage that draws a mesh program's output (binding 93): vertex v = group v / 384, primitive (v / 3) % 128, corner v % 3.
// Same outputs as a translated vertex program (flat / half copies for the pixel stage); clip distances with `use_clips`.
std::string mesh_pull_vs(uint32_t clips, uint32_t attributes, uint32_t flat_copy_mask, uint32_t half_copy_mask, bool use_clips);
bool mend_mesh_pull_vs(std::string& text);  // a saved text of before 2026-12-24: true when it was changed
inline constexpr uint32_t kMaxImages = 16;
// (2026-12-21) Layout::hashed_tex_find: the hash index after the rows of g_tex
inline constexpr uint32_t kTexHashSlots = 128, kTexHashProbes = 8;
inline uint32_t tex_hash(uint32_t key) { return (key * 0x9E3779B1u) >> 25; }  // 7 bits: kTexHashSlots
// Writes the index for `count` rows (4 dwords each, key in dword 0) into `slots` (kTexHashSlots dwords): row + 1 in the
// first free slot of the key's probe window; a key already indexed keeps its first row (as the scan does). A key whose
// window is full is left out: its lookups fall back to the scan.
inline void tex_hash_build(const uint32_t* rows, uint32_t count, uint32_t* slots) {
  for (uint32_t s = 0; s < kTexHashSlots; ++s) slots[s] = 0;
  for (uint32_t r = 0; r < count; ++r) {
    const uint32_t key = rows[r * 4], h = tex_hash(key);
    for (uint32_t k = 0; k < kTexHashProbes; ++k) {
      uint32_t& e = slots[(h + k) & (kTexHashSlots - 1)];
      if (e == 0) { e = r + 1; break; }
      if (rows[(e - 1) * 4] == key) break;  // already indexed (first row wins)
    }
  }
}
inline constexpr uint32_t kMaxComputeImages = 64;  // (2026-12-16) Layout::max_images for executed image programs

// Sampling (images step 2): image_sample_lz / image_sample_l on 2D textures and 2D arrays. The
// S# (4 SGPRs at SSAMP) selects a host sampler from a fixed palette the runtime layer creates once
// (HLSL: SamplerDescriptorHeap[index]): index = mag | min << 1 | mip << 2 | u * 8 + v * 40 +
// border * 200, 600 samplers. Field values (Mesa gfx9.json, MIT; the GFX10 S# layout is the same):
//   * XY_MAG / XY_MIN_FILTER (word2 [21:20] / [23:22]): 1 and 3 (bilinear, aniso bilinear) ->
//     linear, 0 and 2 -> point (anisotropy is not modelled); MIP_FILTER (word2 [27:26]) 2 -> linear;
//   * CLAMP_X / Y (word0 [2:0] / [5:3]) -> palette mode 0 wrap, 1 mirror, 2 clamp, 3 mirror once,
//     4 border: exact for WRAP, MIRROR, CLAMP_LAST_TEXEL, MIRROR_ONCE_LAST_TEXEL, CLAMP_BORDER;
//     the half-border modes map to clamp / mirror once, MIRROR_ONCE_BORDER to mirror once;
//   * BORDER_COLOR_TYPE (word3 [31:30]): transparent black, opaque black, opaque white;
//     REGISTER (a border-colour table) is approximated by transparent black.
// LOD: 0 (lz) or the instruction's, clamped to the S# MIN_LOD / MAX_LOD (word1, unsigned 4.8)
// in the shader; LOD > 0 selects the min filter, otherwise mag (D3D's rule). Arrays: the slice is
// floor(r + 0.5) clamped to the slices. FORCE_UNNORMALIZED (word0 [15]): coordinates are divided
// by the size. Integer textures cannot be sampled on the host: such a sample reads 0.
inline constexpr uint32_t kSamplerPalette = 600;
uint32_t sampler_palette_index(uint32_t s0, uint32_t s2, uint32_t s3);
struct HostSampler {  // what the palette entry `index` must be (for the runtime layer / harness)
  bool mag_linear, min_linear, mip_linear;
  uint32_t address_u, address_v;  // 0 wrap, 1 mirror, 2 clamp, 3 mirror once, 4 border
  uint32_t border;                // 0 transparent black, 1 opaque black, 2 opaque white
};
HostSampler sampler_palette_entry(uint32_t index);

struct Launch {
  std::array<uint32_t, 16> user{};  // user SGPRs as the hardware preloads them
  std::vector<uint32_t> memory;     // guest memory image (HLSL: u1, a raw buffer of the same size)
  Layout layout;
  uint32_t groups = 1;              // thread groups along X (the dump is group 0's)
  std::vector<Image> images;        // registered textures (at most kMaxImages)
  // What a load outside the guest memory image reads (a test input: the image is a stand-in for
  // the console's memory, so this is not hardware behaviour; a failed descriptor range check
  // still reads 0). HLSL: b1.z. Some FSR wave64 programs poll beyond the synthetic image.
  uint32_t oob_value = 0;
  // Base guest byte address represented by memory[0]. Zero preserves the legacy flat image.
  uint32_t memory_base = 0;
  // Console grid shape. x == 0 preserves the legacy `{groups, 1, 1}` grid.
  std::array<uint32_t, 3> group_shape = {0, 1, 1};
  // Vertex / pixel stages (Stage): per lane (group * threads + lane) the initial v0..v3, which
  // replace the compute thread ids; and for pixel lanes the interpolated attributes, kMaxAttributes
  // x 4 f32 bit patterns each.
  std::vector<std::array<uint32_t, 4>> lane_vgprs;
  std::vector<uint32_t> attributes;
};

// One `exp` of one lane (vertex / pixel stages). value[] is what the lane exported, after
// decompression of compressed f16 pairs to f32 bits (components the enable mask leaves out are 0).
struct Export {
  uint32_t lane = 0;    // group * threads + lane
  uint32_t target = 0;  // 0..7 MRT, 12..15 POS, 32.. PARAM
  uint32_t enable = 0;  // per component, after decompression
  bool compressed = false;
  uint32_t value[4] = {0, 0, 0, 0};
};

struct RunResult {
  std::vector<uint32_t> dump;    // layout.lanes() * kDumpPerLane (lane = thread index in group 0)
  std::vector<uint32_t> memory;  // guest memory after the run
  std::vector<Image> images;     // textures after the run
  std::vector<uint32_t> register_trace_offsets;  // executed instruction offsets captured for group 0
  std::vector<uint32_t> register_trace;          // instruction-major, then lane-major, kDumpPerLane dwords
  std::vector<size_t> visited_blocks;  // unique CFG block indices reached during this run
  std::vector<Export> exports;         // vertex / pixel stages
  std::string error;
  uint64_t steps = 0;
};
RunResult interpret(const Program& p, const Launch& launch, bool trace_registers = false);

struct EmitResult {
  // Vertex / pixel stages: PARAM exports / interpolated attributes the program uses (host
  // TEXCOORD0..n-1); the host must link the two stages with the same count.
  uint32_t attributes = 0;
  std::string hlsl;  // cs_6_6 source: numthreads(layout.threads,1,1), b0 = user SGPRs, b1 = memory bytes, u0 = dump, u1 = memory
  std::string error;
  std::vector<uint32_t> register_trace_offsets;  // static instruction-to-slot map for optional trace stores
  uint32_t flat_copies = 0;  // vertex stage: the flat copies it exports (Layout::flat_copy_mask, attributes it has)
  uint32_t half_copies = 0;  // (2026-12-15) vertex stage: the f16 high-half copies it exports (Layout::half_copy_mask)
  uint32_t mesh_clips = 0;  // Layout::mesh: clip-distance float4s per vertex (the slot layout, mesh_slot_bytes)
  // Layout::mesh: host groups in x per console group. 2: its two waves run apart; 1: the program uses LDS (the title's share a vertex
  // remap table between the waves), so both run in one host group with the round scheduler and real barriers.
  uint32_t mesh_groups_x = 2;
  // (2026-12-23) Layout::in_step / lean_barriers, for the logs: blocks where the waves may be apart, barriers placed in front of accesses
  uint32_t waves_apart = 0, barriers_placed = 0, split_barriers = 0;
};
// When nonzero, the matching 3D T# is backed by a live guest GPUVA storage buffer and a texel
// offset table (Vulkan bindings 21 and 22). This is intentionally opt-in and currently used only
// for the validated title RGBA16F XG texture path.
// The attributes a pixel program reads both interpolated and flat (bit k = attribute k).
uint32_t mixed_interp_attributes(const Program& p);
uint32_t half_interp_attributes(const Program& p);
uint32_t mrt_mask(const Program& p);
uint32_t input_vgprs_read(const Program& p);
// (2026-12-22) Precompiled pixel programs come without the SPI_PS_INPUT_ENA word a container has. What the program itself proves: input
// VGPRs v2 and v3 both converted straight to integers (v_cvt_u32_f32 / v_cvt_i32_f32) and never used as interpolation weights are the
// window position x, y (barycentrics are not integer coordinates): 0x302. v4 and v5 both read as inputs too: z and w (0xF02). 0: no proof.
uint32_t position_inputs_from_code(const Program& p);
// (2026-12-24) The mask to translate with where the pipeline's packet gives the true one: that, or what the code proves (0: nothing) when the program cannot
// tell them apart, so that the programs known so far keep their texts.
uint32_t position_inputs(const Program& p, uint32_t given, uint32_t proven);
// (2026-12-16) operands of a scalar memory load (s_load_*: base SGPR pair's first register, soffset register (125 = none,
// a constant offset), byte offset) and of s_mov_b32 (dst, src SGPR), for the draw path's resource-heap placement
struct ScalarLoadOperands { bool valid = false; uint32_t base = 0, soffset = 0, offset = 0; };
ScalarLoadOperands scalar_load_operands(const Instruction& in);
struct ScalarMoveOperands { bool valid = false; uint32_t dst = 0, src = 0; };
ScalarMoveOperands scalar_move_operands(const Instruction& in);  // (2026-12-16) diagnosis: v0..v7 read before written
// (2026-12-15) A 1-D group of fewer threads than a wave (1x1x1, 32x1x1 in wave64): one full wave, EXEC = the first n
// lanes (Layout::active_threads). `n` threads of shape (x, y, z); returns false (layout unchanged) when not applicable.
bool pad_small_group(Layout& layout, uint32_t x, uint32_t y, uint32_t z, bool wave64);
std::string taint_trace(const Program& p, uint32_t reg);  // (2026-12-15) debugging  // (2026-12-15) bit k: the pixel program exports MRTk
// The HLSL of Layout::fast_f16_rtz's conversion: defines uint f2h_rtz_host(uint x).
const char* host_f16_rtz_hlsl();
EmitResult emit_hlsl(const Program& p, const Layout& layout = {}, bool trace_registers = false, uint32_t live_output_key = 0,
                     bool include_instruction_comments = true);

// The byte ranges a program loads with scalar loads (s_load_dword*) from the address pair that
// starts at SGPR `base` with an immediate offset: (offset, bytes) each. `exact` is false when the
// SGPR is read in any other way (copied, offset by a register, used in arithmetic), so the set
// may be incomplete. For the runtime layer: which descriptor-table slots a draw can read.
struct ScalarLoads {
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  bool exact = true;
};
ScalarLoads scalar_loads_from(const Program& p, uint32_t base);
// (2026-12-22) Does the program write memory through buffer descriptors (buffer / format stores, buffer atomics)? Image stores go
// to host images and DS writes to group-shared memory, so a program without these writes no title memory.
bool writes_buffer_memory(const Program& p);
bool writes_memory(const Program& p);  // buffer or image stores / atomics
// (2026-12-22) Layout::wave_split may be used: the program has no s_barrier and no LDS (ds_*) instruction, so its waves never
// meet (the console runs them without any order).
bool wave_split_eligible(const Program& p);
bool uses_lds(const Program& p);  // any ds_* memory instruction
// (2026-12-24) COMPUTE_PGM_RSRC2.TG_SIZE_EN puts one more word behind the group ids: the group's waves in bits [5:0], this wave's number in [11:6].
// Layout does not say so: a program that masks the number out of the register behind the ids has it turned on. That register, or 0.
uint32_t wave_number_register(const Program& p, const Layout& lay);
// The byte offsets, in the table whose address is in SGPRs [base, base+1], of the image
// descriptors (T#) the program's image instructions use: for each image instruction, the last
// scalar load before it (program order) that wrote its descriptor SGPR; when that load reads
// from `base`, the T# is at load offset + 4 * (descriptor SGPR - load destination). `exact` is
// false when an image instruction's descriptor was not found that way (another source).
struct ImageDescriptorUse {
  std::vector<uint32_t> offsets;  // distinct, ascending
  bool exact = true;
};
ImageDescriptorUse image_descriptor_offsets(const Program& p, uint32_t base);
// (2026-12-22) The descriptors a program loads with scalar loads, evaluated on the CPU for given user SGPRs (bindless programs: the
// descriptor's index comes from constant buffers and scalar arithmetic). Instructions are walked in program order; a register is
// known only when everything it came from is known (EXEC and lane reads never are), a forward branch on a known SCC is followed,
// one on an unknown condition is walked through, backward branches are not taken. So the result can miss descriptors (loops,
// lane-dependent indices) and can hold ones the draw does not use, but every entry was read from title memory at `address`.
struct ScalarPlan;  // a program's scalar instructions, decoded once
// (2026-12-24, speed) Which operations are kept: those the 4 and 8 dword loads depend on; only those of the 8 dword ones (T#s: a draw in the fast form looks at
// nothing else, and the result then lacks most of the others); or every one (`gdkcompat scalar-plans` compares them).
enum class ScalarKeep { descriptors, textures, whole };
std::shared_ptr<const ScalarPlan> scalar_plan(const Program& p, ScalarKeep keep = ScalarKeep::descriptors);
size_t scalar_plan_size(const ScalarPlan& plan);
struct ScalarDescriptor {
  uint64_t address = 0;
  uint32_t dwords = 0;  // 8: s_load_dwordx8 (a T#), 4: s_load_dwordx4 (a V#, an S# or a small T#)
  std::array<uint32_t, 8> words{};
};
// `user`: the user SGPRs from s`first`; `read(address, words, dwords)`: title memory, false when unreadable.
void scalar_descriptors(const ScalarPlan& plan, uint32_t first, std::span<const uint32_t> user,
                        const std::function<bool(uint64_t, uint32_t*, uint32_t)>& read, std::vector<ScalarDescriptor>& out);
// Per image instruction, in program order (the order Layout::tex_row_hints numbers its sites): the
// byte offset in the table at user SGPR `base` its T# is loaded from, or UINT32_MAX when not
// located there (another table, a computed address, a register offset).
inline constexpr uint32_t kTexHintSites = 16;
std::vector<uint32_t> image_site_offsets(const Program& p, uint32_t base);

#include "lifter/gfx10_lean_api.inl"  // (2026-12-23) the lean compute form
// Why translator v0 refuses this instruction (empty: handled). For coverage reports.
std::string unsupported_reason(const Instruction& in);

}  // namespace gdk::lifter::gfx10
