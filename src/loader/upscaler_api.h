#pragma once
// (2026-12-28) GDK_PLAY_576: between the title and the upscaler library it ships (amd_fidelityfx_loader_xbox.dll, the public FidelityFX interface: ffxCreateContext, ffxQuery, ffxDispatch, ...).
// That library is built for a render size of 1280x720 and nothing else ("The per-frame renderSize must be 1280x720"); told 1024x576 it makes no context, and the title divides 0 by 0 at its first 3D scene
// (exec391 to 393). Its passes do not make the picture in the play mode anyway: this layer's own upscaler takes their place (light_upscaler.h). So the library is told 1280x720, in copies of the title's
// requests, and records its passes as ever; this layer's upscaler gets the size really drawn. Neither the title nor the library is changed. Nothing here acts unless the title asks for 1024x576.
#include "common/log.h"
#include "loader/title_size.h"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace gdk::upscaler_api {
// The public structures (ffx_api.h, ffx_upscale.h), as far as they are needed.
struct Header { uint64_t type; Header* next; };
struct Resource { void* resource; uint32_t type, format, width, height, depth, mips, flags, usage; uint32_t state, pad; };
struct CreateUpscale { Header h; uint32_t flags, max_render[2], max_upscale[2]; void* message; };
struct DispatchUpscale {
  Header h;
  void* list;
  Resource colour, depth, motion, exposure, reactive, composition, output;
  float jitter[2], motion_scale[2];
  uint32_t render[2], upscale[2];
  uint8_t sharpen, pad0[3];
  float sharpness, frame_ms, pre_exposure;
  uint8_t reset, pad1[3];
  float camera_near, camera_far, camera_fov, metres;
  uint32_t flags;
};
static_assert(sizeof(Resource) == 48 && offsetof(CreateUpscale, max_render) == 20 && offsetof(DispatchUpscale, colour) == 24 && offsetof(DispatchUpscale, jitter) == 360 && offsetof(DispatchUpscale, render) == 376);
inline constexpr uint64_t kCreateUpscale = 0x10000, kDispatchUpscale = 0x10001;
inline constexpr title_size::Size kOwn = title_size::kOwn, kSmall = title_size::kSmall;

inline std::atomic<bool> g_small{false};  // the title gives its upscaler pictures of 1024x576 (this layer's upscaler asks)

// The copies the library gets. False: nothing to change, the title's own request goes on as it is.
inline bool adapt(CreateUpscale& c) {
  if (c.h.type != kCreateUpscale || c.max_render[0] != kSmall.w || c.max_render[1] != kSmall.h) return false;
  c.max_render[0] = kOwn.w, c.max_render[1] = kOwn.h;
  return true;
}
inline bool adapt(DispatchUpscale& d) {
  if (d.h.type != kDispatchUpscale || d.render[0] != kSmall.w || d.render[1] != kSmall.h) return false;
  d.render[0] = kOwn.w, d.render[1] = kOwn.h;
  // The library divides the scale of the motion by the render size: larger by as much, so that what it writes down for its passes stays right for the size really drawn.
  d.motion_scale[0] *= float(kOwn.w) / float(kSmall.w), d.motion_scale[1] *= float(kOwn.h) / float(kSmall.h);
  for (Resource* r : {&d.colour, &d.depth, &d.motion, &d.reactive, &d.composition})
    if (r->resource && r->width == kSmall.w && r->height == kSmall.h) r->width = kOwn.w, r->height = kOwn.h;
  return true;
}

using CreateFn = uint32_t (*)(void**, Header*, const void*);
using CallFn = uint32_t (*)(void**, Header*);
inline std::atomic<CreateFn> g_create{nullptr};
inline std::atomic<CallFn> g_query{nullptr}, g_dispatch{nullptr};

inline uint32_t create(void** context, Header* desc, const void* memory) {
  const CreateFn real = g_create.load();
  if (!desc || desc->type != kCreateUpscale) return real(context, desc, memory);
  CreateUpscale c;
  std::memcpy(&c, desc, sizeof c);
  const uint32_t was[2] = {c.max_render[0], c.max_render[1]};
  const bool small_ = adapt(c);
  const uint32_t r = real(context, small_ ? &c.h : desc, memory);
  if (small_ && r == 0) g_small = true;
  log::info("upscaler library: a context for pictures of at most {}x{} to {}x{} (flags {:#x}){} -> {}", was[0], was[1], c.max_upscale[0], c.max_upscale[1], c.flags, small_ ? ", told 1280x720" : "", r);
  return r;
}
inline uint32_t query(void** context, Header* desc) {
  const uint32_t r = g_query.load()(context, desc);
  static std::atomic<uint32_t> told{0};
  if (desc && told.fetch_add(1) < 12) {
    uint32_t w[4] = {};  // what stands behind the header: sizes, numbers, where the answer goes
    std::memcpy(w, desc + 1, sizeof w);
    log::info("upscaler library: query {:#x} (context {}, {} {} {:#x} {:#x}) -> {}", desc->type, context && *context ? "made" : "none", w[0], w[1], w[2], w[3], r);
  }
  return r;
}
inline uint32_t dispatch(void** context, Header* desc) {
  const CallFn real = g_dispatch.load();
  if (!desc || desc->type != kDispatchUpscale) return real(context, desc);
  DispatchUpscale d;
  std::memcpy(&d, desc, sizeof d);
  const DispatchUpscale was = d;
  const bool small_ = adapt(d);
  const uint32_t r = real(context, small_ ? &d.h : desc);
  static std::atomic<uint32_t> told{0}, failed{0};
  if (const uint32_t n = told.fetch_add(1); n < 3 || (r && failed.fetch_add(1) < 5))
    log::info("upscaler library: picture {}: {}x{} to {}x{}{}, colour {}x{}, depth {}x{}, motion {}x{} scale {} {}, jitter {:.3f} {:.3f}, reset {} -> {}", n, was.render[0], was.render[1], was.upscale[0], was.upscale[1],
              small_ ? " (told 1280x720)" : "", was.colour.width, was.colour.height, was.depth.width, was.depth.height, was.motion.width, was.motion.height, was.motion_scale[0], was.motion_scale[1], was.jitter[0], was.jitter[1], was.reset, r);
  return r;
}
// What the title gets for a function of the library: ours in between while the switch is on, else the library's own.
inline void* between(std::string_view module, std::string_view name, void* real) {
  if (!real || !title_size::wanted() || module != "amd_fidelityfx_loader_xbox.dll") return real;
  if (name == "ffxCreateContext") return g_create = reinterpret_cast<CreateFn>(real), reinterpret_cast<void*>(&create);
  if (name == "ffxQuery") return g_query = reinterpret_cast<CallFn>(real), reinterpret_cast<void*>(&query);
  if (name == "ffxDispatch") return g_dispatch = reinterpret_cast<CallFn>(real), reinterpret_cast<void*>(&dispatch);
  return real;
}
}  // namespace gdk::upscaler_api
