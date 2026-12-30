// M25-A: semantic roles of composed render targets, from the evidence the replay observes.
// Pure logic, shared by the replay (src/hle/d3d12x/d3d12x.cpp) and its self-test
// (gdkcompat selftest-surface-roles). A role is assigned only when every rule holds and the match is
// unique where the role must be unique; anything else stays Role::none (full resolution), with the
// reason. GPU virtual addresses identify surfaces in logs only; no rule depends on their values or on
// the order in which surfaces were seen.
//
// Roles (the title's six-star video frame; 2026-12-02 provenance):
//   back_buffer       a surface PresentX names as the presented plane (at least min_presents times);
//                     3840x2160 R8G8B8A8_UNORM; never sampled. At most kMaxBackBuffers of them.
//   ui_composition    never presented; 3840x2160 R8G8B8A8_UNORM; sampled, and only by draws into
//                     back buffers. Exactly one.
//   video_conversion  never presented; 3840x2160 R8G8B8A8_UNORM_SRGB; every draw into it is a YUV
//                     conversion (it samples three or more single-channel title-memory planes and no
//                     composed surface); sampled, and only by draws into the UI composition surface.
//                     Exactly one.
// Every role also requires: a known title resource description, at least one draw, no draw with a
// partial viewport or scissor, and no reader whose programs load / store / atomically access images
// (texel addressing would depend on the backing size; sampling is normalized).
#pragma once

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace gdk::hle::d3d12x::surface_roles {

enum class Role : uint8_t { none, back_buffer, ui_composition, video_conversion };
inline const char* name(Role r) {
  switch (r) {
    case Role::back_buffer: return "back buffer";
    case Role::ui_composition: return "UI composition";
    case Role::video_conversion: return "video conversion";
    default: return "none";
  }
}

constexpr uint32_t kDxgiRgba8Unorm = 28, kDxgiRgba8UnormSrgb = 29;
constexpr uint32_t kMaxBackBuffers = 3;

struct Evidence {
  uint64_t address = 0;  // identification only
  bool title_resource = false;
  uint32_t width = 0, height = 0, dxgi_format = 0;
  uint32_t presents = 0;                // PresentX named it as the presented plane
  uint32_t draws = 0;                   // draws rendered into it
  uint32_t partial_viewport_draws = 0;  // ... with a viewport / scissor not covering the target
  uint32_t yuv_draws = 0;               // ... that were YUV conversions
  std::set<uint64_t> read_into;         // targets of the draws that sampled it
  uint32_t load_reads = 0;              // reads by programs with image loads / stores / atomics
};

struct Decision {
  Role role = Role::none;
  std::string reason;
};

inline bool common_ok(const Evidence& e, std::string& why) {
  if (!e.title_resource) return why = "no title resource description", false;
  if (e.width != 3840 || e.height != 2160) return why = std::format("{}x{} (not 3840x2160)", e.width, e.height), false;
  if (!e.draws) return why = "never drawn into", false;
  if (e.partial_viewport_draws) return why = std::format("{} draws with a partial viewport / scissor", e.partial_viewport_draws), false;
  if (e.load_reads) return why = std::format("{} reads by programs with image loads / stores", e.load_reads), false;
  return true;
}

// Decides every surface's role. `min_presents`: presents a back buffer needs before it counts.
inline std::map<uint64_t, Decision> classify(const std::vector<Evidence>& in, uint32_t min_presents = 2) {
  std::map<uint64_t, Decision> out;
  std::map<uint64_t, const Evidence*> by;
  for (const auto& e : in) by[e.address] = &e, out[e.address] = {};
  // 1. back buffers
  std::set<uint64_t> bb;
  for (const auto& [a, e] : by) {
    std::string why;
    if (e->presents < min_presents) continue;
    if (!common_ok(*e, why)) {
      out[a].reason = "presented, but " + why;
      continue;
    }
    if (e->dxgi_format != kDxgiRgba8Unorm) {
      out[a].reason = std::format("presented, but DXGI format {} (not R8G8B8A8_UNORM)", e->dxgi_format);
      continue;
    }
    if (!e->read_into.empty()) {
      out[a].reason = "presented, but also sampled by other draws";
      continue;
    }
    bb.insert(a);
  }
  if (bb.size() > kMaxBackBuffers) {
    for (uint64_t a : bb) out[a].reason = std::format("ambiguous: {} back-buffer candidates (at most {})", bb.size(), kMaxBackBuffers);
    bb.clear();
  }
  for (uint64_t a : bb) out[a] = {Role::back_buffer, std::format("presented {} times; 3840x2160 R8G8B8A8_UNORM; full-target draws only; not sampled", by[a]->presents)};
  // 2. UI composition: sampled only by draws into back buffers
  std::vector<uint64_t> ui;
  for (const auto& [a, e] : by) {
    if (bb.contains(a) || e->presents || e->read_into.empty()) continue;
    const bool only_bb = std::all_of(e->read_into.begin(), e->read_into.end(), [&](uint64_t t) { return bb.contains(t); });
    if (!only_bb) continue;
    std::string why;
    if (!common_ok(*e, why)) {
      out[a].reason = "read by back-buffer draws, but " + why;
      continue;
    }
    if (e->dxgi_format != kDxgiRgba8Unorm) {
      out[a].reason = std::format("read by back-buffer draws, but DXGI format {}", e->dxgi_format);
      continue;
    }
    ui.push_back(a);
  }
  if (ui.size() > 1)
    for (uint64_t a : ui) out[a].reason = std::format("ambiguous: {} UI-composition candidates", ui.size());
  else if (ui.size() == 1)
    out[ui[0]] = {Role::ui_composition, std::format("sampled only by draws into {} back buffer(s); 3840x2160 R8G8B8A8_UNORM; full-target draws only; "
                                                    "normalized sampling only",
                                                    by[ui[0]]->read_into.size())};
  const uint64_t ui_addr = ui.size() == 1 ? ui[0] : 0;
  // 3. video conversion: YUV-converted, sampled only into the UI composition surface
  std::vector<uint64_t> vid;
  for (const auto& [a, e] : by) {
    if (!ui_addr || bb.contains(a) || a == ui_addr || e->presents || e->read_into.empty()) continue;
    if (!std::all_of(e->read_into.begin(), e->read_into.end(), [&](uint64_t t) { return t == ui_addr; })) continue;
    std::string why;
    if (!common_ok(*e, why)) {
      out[a].reason = "read into the UI composition surface, but " + why;
      continue;
    }
    if (e->dxgi_format != kDxgiRgba8UnormSrgb) {
      out[a].reason = std::format("read into the UI composition surface, but DXGI format {} (not R8G8B8A8_UNORM_SRGB)", e->dxgi_format);
      continue;
    }
    if (e->yuv_draws != e->draws) {
      out[a].reason = std::format("read into the UI composition surface, but {} of {} draws into it are not YUV conversions", e->draws - e->yuv_draws, e->draws);
      continue;
    }
    vid.push_back(a);
  }
  if (vid.size() > 1)
    for (uint64_t a : vid) out[a].reason = std::format("ambiguous: {} video-conversion candidates", vid.size());
  else if (vid.size() == 1)
    out[vid[0]] = {Role::video_conversion, std::format("every one of {} draws is a YUV conversion; sampled only into the UI composition surface; "
                                                       "3840x2160 R8G8B8A8_UNORM_SRGB",
                                                       by[vid[0]]->draws)};
  for (auto& [a, d] : out)
    if (d.role == Role::none && d.reason.empty()) d.reason = "no role's rules matched";
  return out;
}

}  // namespace gdk::hle::d3d12x::surface_roles
