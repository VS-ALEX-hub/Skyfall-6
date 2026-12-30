#include "hle/d3d12x/lean_bind.h"
#include "hle/d3d12x/compute_images.h"
#include "hle/d3d12x/play_like.h"
#include "hle/d3d12x/play_sharp.h"
#include "hle/d3d12x/rest.h"

#include "common/held_first.h"
#include "common/kept_bytes.h"
#include "common/log.h"
#include "gfx/shader_compiler.h"
#include "hle/vkhost/gpuva.h"
#include "hle/vkhost/vkhost.h"
#include "loader/title_size.h"

#include <Windows.h>

#include <psapi.h>

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace gdk::hle::d3d12x {
namespace lg = lifter::gfx10;
namespace vc = vkhost::compute;

// (2026-12-25) A program's buffer in memory the GPU does not see: it reads zeros there, and its writes are lost. Said, because the picture does not say it
// (exec319: the ray-tracing builder's descriptions, on the C heap; no tree was ever reset or filled).
void lean_outside(uint64_t at) {
  static std::atomic<uint64_t> told{0};
  if (const uint64_t n = ++told; n <= 8 || (n & (n - 1)) == 0) log::warn("replay: lean: a buffer at 0x{:x} is outside the memory the GPU sees: zeros (#{})", at, n);
}
// (2026-12-25) The buffer over the 4 GiB of title memory around an address. It is made when something there is first shown to the GPU, so whoever only wants to bind it has to show
// that first: the lab, where nothing else had, gave a program zeros for all its buffers above 4 GiB, and the game its first ones.
VkBuffer shown_segment(uint64_t at) {
  const uint32_t n = uint32_t(at >> 32);
  if (const VkBuffer b = vkhost::gpuva::segment_buffer(n)) return b;
  lean_import(at & ~0xFFFFull, 0x10000);
  return vkhost::gpuva::segment_buffer(n);
}
// (2026-12-25) A V# that names something and is not taken: its reads are zeros. Each one said once, so that the next such rule does not stay hidden for weeks
void lean_dropped(const uint32_t* w) {
  static std::mutex m;
  static std::set<std::array<uint32_t, 3>> seen;  // stride, records, last word
  std::lock_guard g(m);
  if (seen.size() >= 64 || !seen.insert({w[1] >> 16, w[2], w[3]}).second) return;
  log::warn("replay: lean: buffer {:08x} {:08x} {:08x} {:08x} is not taken (unreadable or too large): zeros", w[0], w[1], w[2], w[3]);
}
void lean_buffers(const lg::DescriptorPlan& plan, const lg::DescriptorValues& val, const std::function<bool(uint64_t)>& readable,
                  std::vector<LeanRange>& ranges, std::vector<char>& none, std::vector<lg::LeanFacts::Buffer>& need) {
  lean_buffers(plan, val, readable, ranges, none, need, nullptr);
}
void lean_buffers(const lg::DescriptorPlan& plan, const lg::DescriptorValues& val, const std::function<bool(uint64_t)>& readable,
                  std::vector<LeanRange>& ranges, std::vector<char>& none, std::vector<lg::LeanFacts::Buffer>& need, bool* aside) {
  ranges.assign(plan.buffers.size(), {}), none.assign(plan.buffers.size(), 0), need.assign(plan.buffers.size(), {});
  for (size_t k = 0; k < plan.buffers.size(); ++k) {
    const auto& b = plan.buffers[k];
    const auto& w = val.buffers[k];
    LeanRange& r = ranges[k];
    auto& n = need[k];
    if (b.found) { none[k] = 1; continue; }  // through the memory windows
    n.rest = b.anywhere;
    if (b.pointer) {
      r.base = (uint64_t(w[0]) | uint64_t(w[1] & 0xFFFF) << 32) & ~3ull;
      r.bytes = b.scalar_open || b.vector ? kBufferCap : b.reach;
      if (r.base >> 40) aside ? void(*aside = true) : lean_outside(r.base);
      if (r.base < 0x10000 || r.base >> 40) r = {};
      if (!aside && r.bytes == kBufferCap && (r.base >> 32) < lg::kLeanCodeSegment && vkhost::gpuva::settled(r.base & ~0xFFFFull, 4, b.stored) != 1 && !vkhost::gpuva::mirrored(reinterpret_cast<const void*>(r.base), 4)) lean_import(r.base, 0x10000, b.stored);
    } else {
      if (!vsharp_range(w.data(), r.base, r.bytes) || ((r.base >> 32) != lg::kLeanCodeSegment && !readable(r.base & ~3ull))) {
        if (w[2] && (w[0] | (w[1] & 0xFFFF)) && !(w[3] >> 30)) aside ? void(*aside = true) : lean_dropped(w.data());  // (type 0 is a buffer's: an image's words in a buffer's place are no loss)
        r = {};
      }
      if (b.indexed) n.stride = uint16_t((w[1] >> 16) & 0x3FFF);
      if (b.selected) n.select = uint16_t(w[3] & 0xFFF);
      if (b.formatted) n.format = uint8_t((w[3] >> 12) & 0x7F);
    }
    r.bytes = std::min(r.bytes, kBufferCap);
    if (r.bytes && (r.base >> 32) != ((r.base + r.bytes - 1) >> 32)) r.bytes = (((r.base >> 32) + 1) << 32) - r.base;
    n.rest = lean_rest(r.base, b.anywhere);
    none[k] = !r.bytes;
  }
}
bool plan_stores(const lg::DescriptorPlan& plan, const lg::DescriptorValues& val, std::vector<std::pair<uint64_t, uint64_t>>& to) {
  to.clear();
  if (val.unread) return false;
  for (size_t k = 0; k < plan.buffers.size(); ++k) {
    const auto& b = plan.buffers[k];
    if (!b.stored) continue;
    if (b.found || b.pointer) return to.clear(), false;
    const auto& w = val.buffers[k];
    if (!w[2]) continue;  // no records: its stores go nowhere
    uint64_t base = 0, bytes = 0;
    const uint32_t oob = (w[3] >> 28) & 3;  // OOB_SELECT, as in scalar_tsharps: 2 checks nothing, 1 only the index, so a store can end past the last record
    if (oob == 2 || !vsharp_range(w.data(), base, bytes)) return to.clear(), false;
    to.push_back({base, oob == 1 ? bytes + 0x10000 : bytes});
  }
  return true;
}
bool lean_usual_order(uint32_t select, uint32_t components) {
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t s = (select >> (3 * c)) & 7;
    if (s != 4 + c && (c < components || s != (c == 3 ? 1u : 0u))) return false;  // (a component the format lacks reads 0, alpha 1)
  }
  return true;
}
static uint32_t components_of(VkFormat f) {
  switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: case VK_FORMAT_S8_UINT:
    case VK_FORMAT_BC4_UNORM_BLOCK: case VK_FORMAT_BC4_SNORM_BLOCK: return 1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R32G32_UINT:
    case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_BC5_UNORM_BLOCK: case VK_FORMAT_BC5_SNORM_BLOCK: return 2;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: case VK_FORMAT_BC6H_UFLOAT_BLOCK: case VK_FORMAT_BC6H_SFLOAT_BLOCK: return 3;
    default: return 4;
  }
}
// GDK_ROW_ORDER=0: the orders as the T#s have them, for a run on variants compiled before 2026-12-24.
static bool row_orders_on() {
  static const bool on = [] { const char* e = std::getenv("GDK_ROW_ORDER"); return !(e && *e == '0'); }();
  return on;
}
uint32_t lean_row_order(const uint32_t* t, VkFormat format) { return row_orders_on() && lean_usual_order(t[3] & 0xFFF, components_of(format)) ? kRowUsualOrder : 0u; }
uint16_t lean_saved_order(const lg::LeanFacts::Image& x) { return x.select == lg::LeanFacts::kLeanIdentity || !row_orders_on() ? x.select : uint16_t(x.select | 0x8000); }
namespace {
constexpr uint32_t kMarks = 0x534B524Du, kNoPlace = 0xFFFFFFu;  // "MRKS"; a descriptor no instruction names
enum : uint32_t { kFormatted = 1, kSelected = 2, kIndexed = 4, kFound = 8, kPointer = 16,  // buffers
                  kOpenImage = 8, kComparedImage = 16, kLoadedAndStored = 32,              // images; the low three bits: their DIM
                  kOpenSampler = 1, kComparedSampler = 2 };
uint32_t mark_of(const lg::DescriptorPlan::Buffer& b) { return (b.formatted ? kFormatted : 0u) | (b.selected ? kSelected : 0u) | (b.indexed ? kIndexed : 0u) | (b.found ? kFound : 0u) | (b.pointer ? kPointer : 0u); }
uint32_t mark_of(const lg::DescriptorPlan::Image& i) { return (i.dim & 7u) | (i.open ? kOpenImage : 0u) | (i.compared ? kComparedImage : 0u) | (i.stored && i.loaded ? kLoadedAndStored : 0u); }
// What the plan does not ask of a descriptor is not a fact of it. True: nothing had to go.
bool trim(uint32_t kind, lg::LeanFacts::Buffer& f) {
  const auto was = f;
  if (!(kind & kIndexed) || (kind & kFound)) f.stride = 0;
  if (!(kind & kSelected) || (kind & kFound)) f.select = 0;
  if (!(kind & kFormatted) || (kind & kFound)) f.format = 0;
  return f == was;
}
bool trim(uint32_t kind, lg::LeanFacts::Image& f) {
  const auto was = f;
  if (kind & kOpenImage) f = {}, f.scaled = was.scaled;  // (its size class is kept by number alone, lean_raise_classes)
  if (!(kind & kComparedImage)) f.compares = false;
  if (!(kind & kLoadedAndStored)) f.load_class = 0;
  return f == was;
}
bool trim(uint32_t kind, lg::LeanFacts::Sampler& f) {
  const auto was = f;
  if (kind & kOpenSampler) f = {};
  if (!(kind & kComparedSampler)) f.compare = 0, f.linear = false;
  return f == was;
}
}  // namespace
std::vector<uint32_t> lean_plan_marks(const lg::DescriptorPlan& plan) {
  const size_t nb = plan.buffers.size(), ni = plan.images.size();
  std::vector<uint32_t> r(nb + ni + plan.samplers.size(), kNoPlace << 8);
  for (const auto& [at, s] : plan.sites) {  // in the program's order
    const auto see = [&](int32_t k, size_t from) { if (k >= 0 && from + size_t(k) < r.size() && r[from + size_t(k)] >> 8 == kNoPlace) r[from + size_t(k)] = std::min(at, kNoPlace) << 8; };
    see(s.buffer, 0), see(s.image, nb), see(s.sampler, nb + ni);
  }
  for (size_t k = 0; k < nb; ++k) r[k] |= mark_of(plan.buffers[k]);
  for (size_t k = 0; k < ni; ++k) r[nb + k] |= mark_of(plan.images[k]);
  for (size_t k = 0; k < plan.samplers.size(); ++k) r[nb + ni + k] |= plan.samplers[k].open ? kOpenSampler : 0u;
  for (const auto& [im, sm] : lean_compared(plan)) r[nb + ni + size_t(sm)] |= kComparedSampler;
  return r;
}
void lean_put_marks(std::vector<uint8_t>& request, const std::vector<uint32_t>& marks) {
  const uint32_t head[2] = {kMarks, uint32_t(marks.size())};
  const auto* const h = reinterpret_cast<const uint8_t*>(head);
  const auto* const p = reinterpret_cast<const uint8_t*>(marks.data());
  request.insert(request.end(), h, h + sizeof head), request.insert(request.end(), p, p + marks.size() * 4);
}
bool lean_take_marks(std::span<const uint8_t> request, size_t& at, std::vector<uint32_t>& marks) {
  marks.clear();
  if (at >= request.size()) return at == request.size();
  uint32_t head[2];
  if (request.size() - at < sizeof head) return false;
  std::memcpy(head, request.data() + at, sizeof head);
  if (head[0] != kMarks || head[1] > (request.size() - at - sizeof head) / 4) return false;
  marks.resize(head[1]);
  if (head[1]) std::memcpy(marks.data(), request.data() + at + sizeof head, size_t(head[1]) * 4);
  at += sizeof head + size_t(head[1]) * 4;
  return true;
}
LeanFit lean_refit(const lg::DescriptorPlan& plan, const std::vector<uint32_t>& marks, lg::LeanFacts& x) {
  static const bool on = [] { const char* v = std::getenv("GDK_REQUEST_MARKS"); return !(v && *v == '0'); }();
  const size_t nb = plan.buffers.size(), ni = plan.images.size(), ns = plan.samplers.size(), ob = x.buffers.size(), oi = x.images.size(), os = x.samplers.size();
  const bool counts = ob == nb && oi == ni && os == ns;
  if (!on) return counts ? LeanFit::same : LeanFit::older;
  const std::vector<uint32_t> now = lean_plan_marks(plan);
  if (marks == now && counts) return LeanFit::same;
  if (marks.empty()) {
    bool may = counts;
    auto copy = x;
    for (size_t k = 0; may && k < nb; ++k) may = trim(now[k], copy.buffers[k]);
    for (size_t k = 0; may && k < ni; ++k) may = trim(now[nb + k], copy.images[k]);
    for (size_t k = 0; may && k < ns; ++k) may = trim(now[nb + ni + k], copy.samplers[k]);
    return may ? LeanFit::same : LeanFit::older;
  }
  if (marks.size() != ob + oi + os) return LeanFit::older;
  lg::LeanFacts y;
  y.counted = x.counted, y.buffers.resize(nb), y.images.resize(ni), y.samplers.resize(ns);
  std::vector<uint32_t> told(now.size(), 0);  // the kinds the facts at this place are known for; bit 8: there are facts
  for (size_t j = 0; j < marks.size(); ++j) {
    const auto at = plan.sites.find(marks[j] >> 8);
    if (at == plan.sites.end()) continue;  // (no instruction there names a descriptor any more)
    const uint32_t part = j < ob ? 0u : j < ob + oi ? 1u : 2u, kind = marks[j] & 255u;
    const int32_t k = part == 0 ? at->second.buffer : part == 1 ? at->second.image : at->second.sampler;
    if (k < 0) continue;
    uint32_t& known = told[(part == 0 ? 0 : part == 1 ? nb : nb + ni) + size_t(k)];
    const bool first = !known;
    known = first ? kind | 256u : known & (kind | 256u);  // (two of then are one now: what both are known for)
    if (part == 0) {
      auto f = x.buffers[j];
      auto& to = y.buffers[size_t(k)];
      trim(now[size_t(k)], f);
      if (!first && (f.stride != to.stride || f.select != to.select || f.format != to.format)) return LeanFit::older;
      if (!first) f.rest = std::max(f.rest, to.rest);
      to = f;
    } else if (part == 1) {
      auto f = x.images[j - ob];
      auto& to = y.images[size_t(k)];
      trim(now[nb + size_t(k)], f);
      if (!first && !(f == to)) return LeanFit::older;
      to = f;
    } else {
      auto f = x.samplers[j - ob - oi];
      auto& to = y.samplers[size_t(k)];
      trim(now[nb + ni + size_t(k)], f);
      if (!first && !(f == to)) return LeanFit::older;
      to = f;
    }
  }
  for (size_t k = 0; k < now.size(); ++k) {  // whether all that is asked for today was told
    const uint32_t asks = now[k] & 255u, known = told[k];
    if (k < nb) {
      if (const uint32_t of = asks & (kFormatted | kSelected | kIndexed); !(asks & kFound) && of && (!known || (known & kFound) || (known & of) != of)) return LeanFit::older;
    } else if (k < nb + ni) {
      if (const uint32_t of = asks & (kComparedImage | kLoadedAndStored); !(asks & kOpenImage) && (!known || (known & kOpenImage) || (known & of) != of)) return LeanFit::older;
    } else if (!(asks & kOpenSampler) && (!known || (known & kOpenSampler) || ((asks & kComparedSampler) && !(known & kComparedSampler)))) return LeanFit::older;
  }
  x = std::move(y);
  return LeanFit::moved;
}
void LeanRefits::note(std::span<const uint8_t> code, size_t instructions, LeanFit fit) {
  const std::string key = lean_code_key(code).substr(0, 16);
  std::lock_guard g(m_);
  Of& o = of_[key];
  ++o.n[size_t(fit)], o.instructions = instructions;
}
void LeanRefits::print(const char* what) {
  std::array<size_t, 3> all{};
  std::vector<std::pair<size_t, std::string>> gone;
  for (const auto& [key, o] : of_) {
    for (size_t k = 0; k < 3; ++k) all[k] += o.n[k];
    if (!o.n[0] && !o.n[1]) gone.push_back({o.instructions, key});
  }
  std::printf("requests of %s: %zu as today's plan has them, %zu put in its order, %zu of an older plan left out\n", what, all[0], all[1], all[2]);
  if (gone.empty()) return;
  std::sort(gone.rbegin(), gone.rend());
  std::printf("%zu programs have only requests of an older plan, a run has to ask again (their instructions):", gone.size());
  for (size_t k = 0; k < gone.size() && k < 100; ++k) std::printf(" %s (%zu)", gone[k].second.c_str(), gone[k].first);
  std::printf("\n"), std::fflush(stdout);
}
uint16_t lean_loaded_order(uint32_t saved) {
  if (saved & 0x8000) return uint16_t(saved & 0xFFF);
  for (uint32_t n = 1; n < 4; ++n) if (lean_usual_order(saved & 0xFFF, n)) return lg::LeanFacts::kLeanIdentity;
  return uint16_t(saved & 0xFFF);
}
bool lean_light_volumes() {
  static const bool on = [] { const char* v = std::getenv("GDK_3D_AS_FLOATS"); return !(v && *v == '0'); }();
  return on;
}
static std::atomic<uint32_t> g_volume_requests{0};
uint32_t lean_volume_requests() { return g_volume_requests.load(); }
uint32_t lean_volume_floats(const lg::DescriptorPlan& plan, lg::LeanFacts& x) {
  uint32_t n = 0;
  if (!lean_light_volumes()) return n;
  for (size_t k = 0; k < x.images.size() && k < plan.images.size(); ++k)
    if (const auto& im = plan.images[k]; im.dim == 2 && im.sampled && !im.open && !im.stored && !im.atomic && x.images[k].type == 1) x.images[k].type = 0, x.images[k].load_class = 0, ++n;
  g_volume_requests += n != 0;
  return n;
}
bool lean_covers(const lg::LeanFacts& b, const lg::LeanFacts& a) {
  if (a.many != b.many) return false;  // (2026-12-26) the larger one serves as well, but is slower to bind, and the smaller serves until it is compiled
  if (a.buffers.size() != b.buffers.size() || a.images.size() != b.images.size() || a.samplers.size() != b.samplers.size()) return false;
  for (size_t k = 0; k < a.buffers.size(); ++k) {
    const auto &x = a.buffers[k], &y = b.buffers[k];
    if (x.rest > y.rest) return false;
    if ((x.stride != y.stride || x.select != y.select || x.format != y.format) && (x.stride || x.select || x.format)) return false;
  }
  for (size_t k = 0; k < a.images.size(); ++k) {
    const auto &x = a.images[k], &y = b.images[k];
    if (x.scaled && !y.scaled) return false;
    // (2026-12-24) An image that was not there and an ordinary one (2D, identity, floating point) have the same facts in a job: until now a variant for whole numbers
    // counted as serving both, and exec287 went without 54104, which lights the screen, and others: their jobs were "covered". 64 variants more.
    if (x.select != y.select || x.type != y.type || x.load_class != y.load_class || x.compares != y.compares) return false;
  }
  for (size_t k = 0; k < a.samplers.size(); ++k)
    if (!(a.samplers[k] == b.samplers[k]) && (!(a.samplers[k] == lg::LeanFacts::Sampler{}) || b.samplers[k].texels)) return false;
  return true;
}
const char* lean_image(const lg::DescriptorPlan::Image& im, const uint32_t* t, uint32_t flags, bool depth, bool can_sample, bool can_store, lg::LeanFacts::Image& n) {
  const uint32_t kind = (flags >> 1) & 7;
  if (kind != lean_image_kind(im.dim)) return kLeanOtherShape;
  if (kind && ((t[4] >> 16) & 0x1FFF)) return "array that does not begin at layer 0";
  // (2026-12-24) Vulkan has no atomics on 8-bit texels: the marks in such an image (0x9da540000, 320 x 180 R8_UINT, min / max / or) are lost, the draw is not. With
  // the image bound since exec291 twelve programs of glass and water were not drawn at all.
  if (im.atomic && !im.atomic64 && (flags & 1) && !(flags & (16 | 32)) && ((t[1] >> 20) & 0x1FF) == 5) {
    static std::atomic<uint32_t> told{0};
    if (++told == 1) log::info("d3d12x: lean: atomics on an R8_UINT image (0x{:x}): the host has none for it, these marks are lost", tsharp_address(t));
    flags = 0;
  }
  n.type = flags & 1 ? (flags & 16 ? 2 : 1) : 0;
  // (2026-12-26) Written as whole numbers and read as something else: a sample of it gives zeros, a load the packed bits. The light volumes were such (lean_light_volumes); any others are told here.
  if (n.type && !im.stored && !im.atomic && !tsharp_whole(t)) {
    static std::mutex m;
    static std::set<std::pair<uint64_t, uint32_t>> told;
    std::lock_guard g(m);
    if (told.size() < 64 && told.insert({tsharp_address(t), (t[1] >> 20) & 0x1FF}).second)
      log::info("lean: 0x{:x} holds whole numbers here, and a T# of format {} reads it as others: {}", tsharp_address(t), (t[1] >> 20) & 0x1FF, im.sampled ? "its samples are zero" : "its loads give the packed bits");
  }
  n.select = flags & (128 | kRowUsualOrder) ? lg::LeanFacts::kLeanIdentity : uint16_t(t[3] & 0xFFF);
  if (im.stored && im.loaded) n.load_class = uint8_t(n.type ? (flags & 32 ? 6 : 0) : (flags >> 8) & 15);
  n.scaled = (flags >> 16) != 0;
  if (flags & kRowSmaller) {  // (2026-12-28, play_like.h) off by default. A sample names a part of the whole, and sizes come from the row: the form for an image of the T#'s size serves as it is
    if (!im.loaded && !im.stored && !im.atomic) n.scaled = false;
    else if (play_like::keep_whole(tsharp_address(t))) log::info("lean: PLAY MODE: texture 0x{:x} is read by the numbers of its texels: it keeps all its levels from the next picture on", tsharp_address(t));
  }
  n.compares = im.compared && depth;
  // (2026-12-26) 64, 32_32_FLOAT, too: n.type says that the host image holds the bits (R32G32_UINT)
  if (const uint32_t tf = (t[1] >> 20) & 0x1FF; im.atomic64) return n.type && (tf == 62 || tf == 64) && !n.scaled && can_store ? nullptr : "a 64-bit maximum in another format than 32_32_UINT";
  if (im.atomic && n.type && !(flags & 32)) return "atomics on a format the host has none for";
  if ((im.stored || im.atomic) && !can_store) return "store to an image that is only read on the host";
  if ((im.sampled || im.loaded) && !can_sample) return "image without a view to read";
  return nullptr;
}
bool lean_other_shape(const char* no, const lg::DescriptorPlan::Image& im, const uint32_t* t, uint32_t pso, size_t k) {
  if (no != kLeanOtherShape || im.stored || im.atomic) return false;
  static std::mutex m;
  static std::set<std::pair<uint32_t, size_t>> told;
  std::lock_guard g(m);
  if (told.size() < 160 && told.insert({pso, k}).second)
    log::info("lean: pso {} image {}: an instruction for {} finds a T# of type {} at 0x{:x} ({}x{}, format {}): reads zero", pso, k,
              im.dim == 2 ? "3D" : im.dim == 5 ? "2D arrays" : im.dim == 3 ? "cubes" : "2D", (t[3] >> 28) & 0xF, tsharp_address(t),
              (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, ((t[2] >> 14) & 0x3FFF) + 1, (t[1] >> 20) & 0x1FF);
  return true;
}
void lean_samplers(const lg::DescriptorPlan& plan, const lg::DescriptorValues& val, const std::vector<std::pair<int32_t, int32_t>>& compared,
                   const std::vector<char>& no_image, lg::LeanFacts& need) {
  need.samplers.assign(plan.samplers.size(), {});
  for (size_t k = 0; k < plan.samplers.size(); ++k) need.samplers[k].texels = (val.samplers[k][0] >> 15) & 1;
  for (const auto& [im, sm] : compared)
    if (plan.images[size_t(im)].open || (!no_image[size_t(im)] && !need.images[size_t(im)].compares)) {
      const auto& w = val.samplers[size_t(sm)];
      need.samplers[size_t(sm)].compare = uint8_t((w[0] >> 12) & 7), need.samplers[size_t(sm)].linear = (w[2] >> 20) & 1;
    }
}
// programs/lean/classes.txt: a line per program, the first half of its digest and a digit for each of its buffers.
namespace {
struct ClassBook {
  std::mutex m;
  bool read = false;
  std::unordered_map<std::string, std::string> of;
} g_classes;
std::filesystem::path class_file() {
  const auto d = vc::pipeline_store_dir();
  return d.empty() ? d : d / "programs" / "lean" / "classes.txt";
}
void read_classes() {  // caller holds g_classes.m
  if (std::exchange(g_classes.read, true)) return;
  const auto path = class_file();
  std::FILE* f = path.empty() ? nullptr : _wfopen(path.c_str(), L"rb");
  if (!f) return;
  char line[1280], key[65], digits[1101];
  while (std::fgets(line, sizeof line, f)) if (std::sscanf(line, "%64s %1100s", key, digits) == 2) g_classes.of[key] = digits;
  std::fclose(f);
}
std::string class_key(std::span<const uint8_t> code) { return gfx::ShaderCompiler::digest_hex(code.data(), code.size()).substr(0, 32); }
// programs/lean/variants.bin and variants_draws.bin: "GDKVARS1", then {key (32 characters), stages, words, the words}; a stage: 3 counts, then its facts.
struct VariantBook {
  std::mutex m;
  bool read = false;
  std::unordered_map<std::string, std::vector<LeanFactsPair>> of;
} g_variants;
constexpr char kVariantMagic[8] = {'G', 'D', 'K', 'V', 'A', 'R', 'S', '1'};
std::filesystem::path variant_file(bool draws) {
  const auto d = vc::pipeline_store_dir();
  return d.empty() ? d : d / "programs" / "lean" / (draws ? "variants_draws.bin" : "variants.bin");
}
void read_variants(const std::filesystem::path& path) {
  std::FILE* f = path.empty() ? nullptr : _wfopen(path.c_str(), L"rb");
  if (!f) return;
  char magic[8] = {}, key[32];
  uint32_t head[2];
  std::vector<uint32_t> w;
  bool ok = std::fread(magic, 1, 8, f) == 8 && !std::memcmp(magic, kVariantMagic, 8);
  while (ok && std::fread(key, 1, 32, f) == 32 && std::fread(head, 4, 2, f) == 2 && head[0] <= 2 && head[1] <= 65536) {
    w.resize(head[1]);
    if (std::fread(w.data(), 4, w.size(), f) != w.size()) break;
    LeanFactsPair x;
    size_t at = 0;
    for (uint32_t s = 0; ok && s < head[0]; ++s) {
      if (ok = at + 3 <= w.size(); !ok) break;
      const size_t nb = w[at] & 0x7FFFFFFFu, ni = w[at + 1], ns = w[at + 2];
      x[s].many = w[at] >> 31;
      at += 3;
      if (ok = nb <= 4096 && ni <= 4096 && ns <= 4096 && at + 2 * nb + 2 * ni + ns <= w.size(); !ok) break;
      for (size_t k = 0; k < nb; ++k, at += 2) x[s].buffers.push_back({uint16_t(w[at]), uint16_t(w[at] >> 16), uint8_t(w[at + 1]), uint8_t((w[at + 1] >> 8) & 3)});
      for (size_t k = 0; k < ni; ++k, at += 2) x[s].images.push_back({uint16_t(w[at]), uint8_t(w[at] >> 16), uint8_t(w[at] >> 24), (w[at + 1] & 1) != 0, (w[at + 1] & 2) != 0});
      for (size_t k = 0; k < ns; ++k, ++at) x[s].samplers.push_back({uint8_t(w[at]), ((w[at] >> 8) & 1) != 0, ((w[at] >> 9) & 1) != 0});
    }
    if (ok) g_variants.of[std::string(key, 32)].push_back(std::move(x));
  }
  std::fclose(f);
}
}  // namespace
std::string lean_code_key(std::span<const uint8_t> code) { return class_key(code); }
const std::vector<LeanFactsPair>& lean_known_variants(const std::string& key) {
  static const std::vector<LeanFactsPair> none;
  std::lock_guard g(g_variants.m);
  if (!std::exchange(g_variants.read, true)) {
    read_variants(variant_file(false)), read_variants(variant_file(true));
    size_t n = 0;
    for (const auto& [k, v] : g_variants.of) n += v.size();
    log::info("lean: the store knows {} variants of {} programs", n, g_variants.of.size());
  }
  const auto it = g_variants.of.find(key);
  return it == g_variants.of.end() ? none : it->second;  // (never changed after they are read)
}
void lean_save_variants(const std::map<std::string, std::vector<LeanFactsPair>>& of, bool draws) {
  const auto path = variant_file(draws);
  if (path.empty() || of.empty()) return;
  std::vector<uint8_t> b(kVariantMagic, kVariantMagic + 8);
  const auto put = [&](const void* p, size_t n) { b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
  for (const auto& [key, list] : of)
    for (const LeanFactsPair& x : list) {
      std::vector<uint32_t> w;
      for (const auto& f : x) {
        w.push_back(uint32_t(f.buffers.size()) | uint32_t(f.many) << 31), w.push_back(uint32_t(f.images.size())), w.push_back(uint32_t(f.samplers.size()));
        for (const auto& v : f.buffers) w.push_back(v.stride | uint32_t(v.select) << 16), w.push_back(v.format | uint32_t(v.rest) << 8);
        for (const auto& i : f.images) w.push_back(i.select | uint32_t(i.type) << 16 | uint32_t(i.load_class) << 24), w.push_back(uint32_t(i.scaled) | uint32_t(i.compares) << 1);
        for (const auto& s : f.samplers) w.push_back(s.compare | uint32_t(s.linear) << 8 | uint32_t(s.texels) << 9);
      }
      const uint32_t head[2] = {2, uint32_t(w.size())};
      if (key.size() != 32) continue;
      put(key.data(), 32), put(head, sizeof head), put(w.data(), w.size() * 4);
    }
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  auto tmp = path;
  tmp += std::format(".{}", GetCurrentProcessId());
  bool ok = false;
  if (std::FILE* f = _wfopen(tmp.c_str(), L"wb")) ok = std::fwrite(b.data(), 1, b.size(), f) == b.size(), ok = std::fclose(f) == 0 && ok;
  if (ok) std::filesystem::rename(tmp, path, ec);
  if (!ok || ec) std::filesystem::remove(tmp, ec);
}
std::vector<uint8_t> lean_known_classes(std::span<const uint8_t> code, size_t buffers, size_t images) {
  std::vector<uint8_t> r(buffers + images, 0);
  if (r.empty() || code.empty()) return r;
  const std::string key = class_key(code);
  std::lock_guard g(g_classes.m);
  read_classes();
  if (const auto it = g_classes.of.find(key); it != g_classes.of.end() && (it->second.size() == buffers || it->second.size() == r.size()))  // (without images: from before)
    for (size_t k = 0; k < it->second.size(); ++k) r[k] = uint8_t(std::clamp(it->second[k] - '0', 0, k < buffers ? 2 : 1));
  return r;
}
void lean_note_classes(std::span<const uint8_t> code, const lg::LeanFacts& x) {
  const size_t nb = x.buffers.size(), ni = x.images.size();
  if (!(nb + ni) || code.empty()) return;
  const std::string key = class_key(code);
  std::lock_guard g(g_classes.m);
  read_classes();
  std::string& d = g_classes.of[key];
  if (d.size() != nb && d.size() != nb + ni) d.assign(nb, '0');
  d.resize(nb + ni, '0');
  for (size_t k = 0; k < nb; ++k) d[k] = std::max(d[k], char('0' + x.buffers[k].rest));
  for (size_t k = 0; k < ni; ++k) if (x.images[k].scaled) d[nb + k] = '1';
}
void lean_save_classes() {
  const auto path = class_file();
  std::lock_guard g(g_classes.m);
  if (path.empty() || g_classes.of.empty()) return;
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  auto tmp = path;
  tmp += std::format(".{}", GetCurrentProcessId());
  bool ok = false;
  if (std::FILE* f = _wfopen(tmp.c_str(), L"wb")) {
    ok = true;
    for (const auto& [key, digits] : g_classes.of) ok = std::fprintf(f, "%s %s\n", key.c_str(), digits.c_str()) > 0 && ok;
    ok = std::fclose(f) == 0 && ok;
  }
  if (ok) std::filesystem::rename(tmp, path, ec);
  if (!ok || ec) std::filesystem::remove(tmp, ec);
}
// ---- builds beside the game ----
size_t lean_quick_most() {
  static const size_t n = [] { const char* v = std::getenv("GDK_LEAN_BUILD_MAX"); return v && *v ? size_t(std::strtoull(v, nullptr, 10)) : size_t(1500); }();
  return n;
}
BuildSize lean_build_size(size_t instructions) {
  static const size_t middle = [] { const char* v = std::getenv("GDK_LEAN_BUILD_MIDDLE"); return v && *v ? size_t(std::strtoull(v, nullptr, 10)) : size_t(6000); }();
  if (instructions <= lean_quick_most()) return BuildSize::quick;
  return lean_quick_most() > 1 && instructions <= middle ? BuildSize::middle : BuildSize::large;  // (GDK_LEAN_BUILD_MAX=1: nothing is built beside the game)
}
uint64_t lean_build_need(BuildSize size, size_t instructions, const BuildCost& c) {
  if (c.n < 4) return size == BuildSize::quick ? 32 : 256 + instructions / 16;
  return std::max<uint64_t>(32, (uint64_t(std::max<int64_t>(0, c.grew_mib / int64_t(c.n))) + c.helper_mib) * 5 / 4);
}
bool lean_may_build(BuildSize size, uint64_t need_mib, bool busy, const BuildRoom& r) {
  if (size == BuildSize::large) return !busy && r.private_mib <= 7000;
  constexpr uint64_t held = 10000, below = 240, floor = 2560, distance = 400;  // the guard's lines
  const uint64_t left = r.left_mib > (1ull << 40) ? held - std::min(held, r.private_mib) : r.left_mib - std::min(below, r.left_mib);
  if (left < need_mib + distance || r.free_mib < floor + distance + need_mib) return false;
  return size == BuildSize::quick || (!busy && r.free_mib >= 3072);
}
bool lean_ask_again(uint64_t& at, uint32_t& tries, std::string_view error, uint64_t now) {
  if (error.starts_with("lean form: ")) return false;
  if (!at) return at = now + std::min<uint64_t>(30000ull << std::min(tries, 5u), 600000), false;
  if (now < at) return false;
  return at = 0, ++tries, true;
}
namespace {
std::atomic<const BuildRoom*> g_test_room{nullptr};
struct BuildQueue {
  struct Build { BuildSize size = BuildSize::quick; std::function<void()> run; };
  std::mutex m;
  std::condition_variable wake;
  std::multimap<size_t, Build> waiting;  // by instructions
  int heavy = 0, running = 0;            // being built: middle or large, all
  uint64_t done = 0;
  std::array<BuildCost, 3> cost{};       // by size
  bool stop = false;
  std::vector<std::thread> team;
  static size_t private_mib() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    return K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc) ? pmc.PrivateUsage >> 20 : 0;
  }
  static BuildRoom room() {
    if (const BuildRoom* const t = g_test_room.load(std::memory_order_acquire)) return *t;
    BuildRoom r;
    MEMORYSTATUSEX s{sizeof s};
    if (GlobalMemoryStatusEx(&s)) r.free_mib = s.ullAvailPhys >> 20;
    r.private_mib = private_mib(), r.left_mib = vkhost::compute::room_in_job() >> 20;
    return r;
  }
  void work() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::optional<HeldFirst> first(std::in_place);  // (common/held_first.h) while it holds `m`
    std::unique_lock l(m);
    while (!stop) {
      const BuildRoom r = room();
      auto it = waiting.begin();
      while (it != waiting.end() && !lean_may_build(it->second.size, lean_build_need(it->second.size, it->first, cost[size_t(it->second.size)]), heavy > 0, r)) ++it;
      if (it == waiting.end()) {
        wake.wait_for(l, std::chrono::milliseconds(waiting.empty() ? 5000 : 500));
        continue;
      }
      const Build b = std::move(it->second);
      const size_t instructions = it->first;
      const int alone = b.size != BuildSize::quick;
      waiting.erase(it), heavy += alone, ++running;
      l.unlock(), first.reset();
      vkhost::compute::take_helper_peak();
      const size_t before = private_mib();
      const uint64_t t0 = GetTickCount64();
      b.run();
      const int64_t grew = int64_t(private_mib()) - int64_t(before);
      const uint64_t helper = vkhost::compute::take_helper_peak() >> 20;
      if (instructions) log::info("lean: built beside the game in {} ms: {} instructions; the process holds {:+} MiB more than before (what the game took meanwhile included), the driver's helper took at most {} MiB", GetTickCount64() - t0, instructions, grew, helper);
      first.emplace(), l.lock();
      auto& c = cost[size_t(b.size)];
      if (instructions) ++c.n, c.grew_mib += grew, c.helper_mib = std::max(c.helper_mib, helper);  // (0: only a file is written)
      heavy -= alone, --running, ++done;
    }
  }
  ~BuildQueue() {
    { std::lock_guard g(m); stop = true, waiting.clear(); }
    wake.notify_all();
    for (auto& t : team) t.join();
  }
};
BuildQueue& build_queue() {  // made at the first build, so it ends before what the builds refer to
  static BuildQueue q;
  return q;
}
}  // namespace
void lean_build_later(size_t instructions, bool large, std::function<void()> build) {
  BuildQueue& q = build_queue();
  std::lock_guard g(q.m);
  if (q.team.empty()) for (int k = 0; k < 2; ++k) q.team.emplace_back([&q] { q.work(); });
  q.waiting.insert({instructions, {large ? BuildSize::large : lean_build_size(instructions), std::move(build)}});
  q.wake.notify_one();
}
void lean_test_room(const BuildRoom* r) { g_test_room.store(r, std::memory_order_release); }
namespace {
struct Missed {
  struct One { size_t instructions = 0; uint64_t times = 0, threads = 0; std::string why; };
  std::mutex m;
  std::map<std::pair<bool, uint32_t>, One> of;  // by pipeline, those of draws apart
};
Missed& missed() { static Missed& x = *new Missed; return x; }
}  // namespace
void lean_missed(bool draw, uint32_t pso, size_t instructions, uint64_t threads, std::string_view why) {
  title_size::lacks_form(draw);  // (GDK_PLAY_576: counts for the log)
  {
    Missed& x = missed();
    std::lock_guard g(x.m);
    auto& o = x.of[{draw, pso}];
    o.instructions = std::max(o.instructions, instructions), ++o.times, o.threads += threads;
    if (o.why != why) o.why = why;
  }
  if (const std::string line = lean_missed_line(GetTickCount64()); !line.empty()) log::info("{}", line);
}
std::string lean_missed_line(uint64_t now) {
  static std::atomic<uint64_t> told{0};
  uint64_t was = told.load(std::memory_order_relaxed);
  if (!was) return told.compare_exchange_strong(was, now), std::string();
  if (now < was + 30000 || !told.compare_exchange_strong(was, now)) return {};
  decltype(Missed::of) of;
  {
    Missed& x = missed();
    std::lock_guard g(x.m);
    of.swap(x.of);
  }
  if (of.empty()) return {};
  std::array<std::array<size_t, 3>, 2> count{};
  std::array<uint64_t, 2> times{};
  std::vector<std::pair<std::pair<uint64_t, uint64_t>, const std::pair<const std::pair<bool, uint32_t>, Missed::One>*>> most;
  for (const auto& e : of) ++count[e.first.first][size_t(lean_build_size(e.second.instructions))], times[e.first.first] += e.second.times, most.push_back({{e.second.threads, e.second.times}, &e});
  std::sort(most.begin(), most.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::array<size_t, 3> waits{};
  int running = 0;
  uint64_t done = 0;
  std::array<BuildCost, 3> cost{};
  {
    BuildQueue& q = build_queue();
    std::lock_guard g(q.m);
    for (const auto& w : q.waiting) ++waits[size_t(w.second.size)];
    running = q.running, done = q.done, cost = q.cost;
  }
  const BuildRoom r = BuildQueue::room();
  std::string t = std::format("lean: forms that are missing, last {} s: pipelines of dispatches {} quick, {} middle, {} large ({} times), of draws {} quick, {} middle, {} large ({} times); {} + {} + {} wait to be built, {} being built, {} done; "
                              "the process holds {} MiB, {} left to it, {} MiB free; lost most:", (now - was) / 1000, count[0][0], count[0][1], count[0][2], times[0], count[1][0], count[1][1], count[1][2], times[1], waits[0], waits[1],
                              waits[2], running, done, r.private_mib, r.left_mib > (1ull << 40) ? std::string("no limit") : std::format("{} MiB", r.left_mib), r.free_mib);
  for (size_t k = 0; k < 2; ++k)
    if (cost[k].n) t.insert(t.rfind(" lost most:"), std::format(" measured: {} {} builds, {:.1f} MiB more each, a helper of at most {} MiB;", cost[k].n, k ? "middle" : "quick", double(cost[k].grew_mib) / cost[k].n, cost[k].helper_mib));
  size_t shown[2] = {};
  for (const auto& [n, e] : most) {
    if (++shown[e->first.first] > 6) continue;
    t += std::format(" {} pso {} ({} instructions, {} times", e->first.first ? "draws of" : "dispatches of", e->first.second, e->second.instructions, e->second.times);
    if (e->second.threads) t += std::format(", {} threads", e->second.threads);
    t += std::format(": {});", e->second.why.substr(0, 60));
  }
  return t;
}
size_t lean_builds_waiting() {
  BuildQueue& q = build_queue();
  std::lock_guard g(q.m);
  return q.waiting.size();
}
void lean_raise_classes(lg::LeanFacts& x, std::vector<uint8_t>& widest) {
  const size_t nb = x.buffers.size();
  widest.resize(nb + x.images.size(), 0);
  for (size_t k = 0; k < nb; ++k) x.buffers[k].rest = widest[k] = std::max(x.buffers[k].rest, widest[k]);
  for (size_t k = 0; k < x.images.size(); ++k) x.images[k].scaled = widest[nb + k] = uint8_t(x.images[k].scaled || widest[nb + k]);
}
std::vector<char> lean_cube_samplers(const lg::Program& program, const lg::DescriptorPlan& plan) {
  static const bool on = [] { const char* v = std::getenv("GDK_CUBE_EDGES"); return !(v && *v == '0'); }();
  std::vector<char> cubes(plan.samplers.size(), 0), others(plan.samplers.size(), 0);
  if (!on) return cubes;
  for (const auto& in : program.instructions) {
    if (in.format != lg::Format::MIMG) continue;
    const auto at = plan.sites.find(in.offset);
    if (at == plan.sites.end() || at->second.sampler < 0) continue;
    (((in.words[0] >> 3) & 7) == 3 ? cubes : others)[size_t(at->second.sampler)] = 1;
  }
  for (size_t k = 0; k < cubes.size(); ++k) if (others[k]) cubes[k] = 0;
  return cubes;
}
std::vector<std::pair<int32_t, int32_t>> lean_compared(const lg::DescriptorPlan& plan) {
  std::vector<std::pair<int32_t, int32_t>> r;
  for (const auto& [at, x] : plan.sites)
    if (x.image >= 0 && x.sampler >= 0 && plan.images[size_t(x.image)].compared) r.push_back({x.image, x.sampler});
  return r;
}
bool lean_fits(const lg::LeanFacts& v, const lg::LeanFacts& need, const std::vector<char>& no_buffer, const std::vector<char>& no_image, const lg::DescriptorPlan& plan,
               const std::vector<std::pair<int32_t, int32_t>>& compared, const lg::DescriptorValues* val) {
  if (v.counted != need.counted || v.buffers.size() != need.buffers.size() || v.images.size() != need.images.size() || v.samplers.size() != need.samplers.size()) return false;
  for (size_t k = 0; k < need.buffers.size(); ++k) {
    const auto &a = v.buffers[k], &b = need.buffers[k];
    if (!no_buffer[k] && (a.stride != b.stride || a.select != b.select || a.format != b.format || b.rest > a.rest)) return false;
  }
  for (size_t k = 0; k < need.images.size(); ++k) {
    const auto &a = v.images[k], &b = need.images[k];
    if (!no_image[k] && (a.select != b.select || a.type != b.type || a.load_class != b.load_class || (b.scaled && !a.scaled) || (a.compares && !b.compares))) return false;
    // (2026-12-24) The form that compares by itself also reads what the host could compare, given the sampler's operation and filter: the shadow atlas was a depth
    // image in one scene and a texture in the next, and the largest lighting programs waited for a variant each time (78 of exec286's new jobs).
    if (!no_image[k] && b.compares && !a.compares)
      for (const auto& [im, sm] : compared)
        if (size_t(im) == k) {
          if (!val) return false;
          const auto& w = val->samplers[size_t(sm)];
          if (plan.samplers[size_t(sm)].open || v.samplers[size_t(sm)].compare != uint8_t((w[0] >> 12) & 7) || v.samplers[size_t(sm)].linear != bool((w[2] >> 20) & 1)) return false;
        }
  }
  for (size_t k = 0; k < need.samplers.size(); ++k) {
    if (v.samplers[k] == need.samplers[k]) continue;
    if (v.samplers[k].texels != need.samplers[k].texels) return false;
    for (const auto& [im, sm] : compared)
      if (size_t(sm) == k && (plan.images[size_t(im)].open || (!no_image[size_t(im)] && !need.images[size_t(im)].compares))) return false;
  }
  return true;
}
void lean_settle(lg::LeanFacts& need, const lg::DescriptorPlan& plan, const lg::DescriptorValues& val, const std::vector<std::pair<int32_t, int32_t>>& compared,
                 const std::vector<char>& no_image, const std::vector<const lg::LeanFacts*>& seen) {
  for (const auto& [im, sm] : compared) {
    const size_t i = size_t(im), s = size_t(sm);
    if (plan.images[i].open || plan.samplers[s].open) continue;
    need.images[i].scaled = true;  // (the shadow atlas is smaller here in most scenes; at full size the factor is 1)
    const bool both = std::any_of(seen.begin(), seen.end(), [&](const lg::LeanFacts* x) { return i < x->images.size() && x->images[i].compares != need.images[i].compares; });
    if (!no_image[i] && !(both && need.images[i].compares)) continue;
    // every other image this sampler compares has to agree
    if (std::any_of(compared.begin(), compared.end(), [&](const auto& o) { return o.second == sm && o.first != im && need.images[size_t(o.first)].compares && !no_image[size_t(o.first)]; })) continue;
    need.images[i].compares = false;
    need.samplers[s].compare = uint8_t((val.samplers[s][0] >> 12) & 7), need.samplers[s].linear = (val.samplers[s][2] >> 20) & 1;
  }
}
void lean_widen(lg::LeanFacts& need, const lg::LeanFacts& last, const std::vector<char>& no_buffer, const std::vector<char>& no_image) {
  for (size_t k = 0; k < need.buffers.size(); ++k)
    if (no_buffer[k]) need.buffers[k] = last.buffers[k];
    else need.buffers[k].rest = std::max(need.buffers[k].rest, last.buffers[k].rest);
  for (size_t k = 0; k < need.images.size(); ++k)
    if (no_image[k]) need.images[k] = last.images[k];
    else need.images[k].scaled |= last.images[k].scaled;
}
uint32_t lean_extra(const lg::LeanExtra& x, uint64_t base, const uint32_t* t, uint32_t flags) {
  if (x.kind == lg::LeanExtra::buffer_rest) return uint32_t(base & 63);
  const uint32_t sx = (flags >> 16) & 255, sy = flags >> 24, level = lean_row_level(t, flags);
  if (x.kind == lg::LeanExtra::image_scale) return (sx ? sx : 256u) | (sy ? sy : 256u) << 16;
  const uint32_t size[3] = {std::max(1u, ((((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1u) >> level), std::max(1u, (((t[2] >> 14) & 0x3FFF) + 1u) >> level), (t[4] & 0x1FFF) + 1u};
  if (x.kind == lg::LeanExtra::image_step) return std::bit_cast<uint32_t>(1.0f / float(size[std::min(x.part, 2u)]));
  return std::bit_cast<uint32_t>(float(std::max(1u, x.part ? (sy ? size[1] * sy / 256 : size[1]) : (sx ? size[0] * sx / 256 : size[0]))));
}
std::pair<VkFormat, uint32_t> lean_empty_format(const lg::DescriptorPlan::Image& im, const lg::LeanFacts::Image& x, bool sampled) {
  static constexpr std::pair<VkFormat, uint32_t> kFormats[8] = {
      {VK_FORMAT_R8G8B8A8_UNORM, 4},       {VK_FORMAT_R8G8B8A8_UNORM, 4},       {VK_FORMAT_R32_SFLOAT, 4}, {VK_FORMAT_R16G16_SFLOAT, 4},
      {VK_FORMAT_R16G16B16A16_SFLOAT, 8}, {VK_FORMAT_R32G32B32A32_SFLOAT, 16}, {VK_FORMAT_R32_UINT, 4},   {VK_FORMAT_R32G32B32A32_UINT, 16}};
  if (im.atomic64) return {VK_FORMAT_R32G32_UINT, 8};
  const uint32_t cls = sampled ? (x.type ? 7u : 0u) : im.atomic && x.type ? 6u : im.loaded && x.load_class ? x.load_class : x.type ? 7u : 0u;
  return kFormats[cls & 7];
}
// (2026-12-26, speed) Every sampler of every draw and dispatch was looked up under one lock, five to forty of them each. None is ever let go, so a thread may keep what it was given.
// GDK_SAMPLERS_KEPT=0: as before.
static bool samplers_kept() {
  static const bool on = [] { const char* v = std::getenv("GDK_SAMPLERS_KEPT"); return !(v && *v == '0'); }();
  return on;
}
VkSampler lean_sampler(const std::array<uint32_t, 4>& w, bool compare, bool cube) {
  if (cube) return lean_sampler({(w[0] & ~0x1FFu) | 2u | 2u << 3 | 2u << 6, w[1], w[2], w[3]}, compare);  // (CLAMP_X, _Y, _Z: the last texel)
  static std::mutex m;
  static std::map<std::array<uint32_t, 5>, vc::Sampler> made;
  // (2026-12-26) LOD_BIAS too (word 2 [13:0], signed 6.8), and with GDK_ANISO=<2..16> the anisotropy of samplers that ask for it: as much as the S# says (word 0 [11:9]), at most that.
  // The samplers a program finds at run time come without both (open_sampler masks them).
  // (2026-12-29, play_sharp.h) in the play mode what GDK_PLAY_ANISO says, or GDK_ANISO, and these samplers take finer textures (GDK_PLAY_LEVEL)
  static const float most = [] {
    if (const auto& p = play_sharp::now(); p.on) return std::min(p.aniso, vkhost::info().max_anisotropy);
    const char* v = play_like::on(play_like::kFilter) ? nullptr : std::getenv("GDK_ANISO");
    return std::min(v && *v ? float(std::atof(v)) : 1.0f, vkhost::info().max_anisotropy);
  }();
  const std::array<uint32_t, 5> key = {w[0] & (most > 1.0f ? 0x7FFFu : 0x71FFu), w[1] & 0xFFFFFFu, w[2] & 0x0CF03FFFu, w[3] & 0xC0000000u, compare};
  struct Kept { std::array<uint32_t, 5> key{}; VkSampler sampler = VK_NULL_HANDLE; };
  static thread_local std::array<Kept, 64> given;
  Kept& own = given[((key[0] ^ (key[1] * 0x85EBCA77u) ^ (key[2] * 0xC2B2AE3Du) ^ (key[3] >> 5) ^ (key[4] << 9)) * 0x9E3779B1u) >> 26];
  if (play_sharp::now().on)
    if (static thread_local uint32_t n = 0; !(++n & 63)) ++play_sharp::g_samplers.handed, play_sharp::g_samplers.handed_slanted += ((w[2] >> 20) & 3) == 3 && !compare;
  if (own.sampler && own.key == key && samplers_kept()) return own.sampler;
  std::lock_guard g(m);
  auto [it, fresh] = made.try_emplace(key);
  if (!fresh) return own.key = key, own.sampler = it->second.sampler;
  if (play_like::on(play_like::kFilter)) play_like::sampler_made(((w[2] >> 20) & 3) == 3 && !compare ? (w[0] >> 9) & 7 : 0u);
  static constexpr VkSamplerAddressMode kModes[8] = {
      VK_SAMPLER_ADDRESS_MODE_REPEAT,        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,   VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE};
  const auto mode = [&](uint32_t n) {
    const VkSamplerAddressMode a = kModes[n & 7];
    return a == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE && !vkhost::info().sampler_mirror_clamp_to_edge ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : a;
  };
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = (w[2] >> 20) & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  si.minFilter = (w[2] >> 22) & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  si.mipmapMode = ((w[2] >> 26) & 3) == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  si.addressModeU = mode(w[0]), si.addressModeV = mode(w[0] >> 3), si.addressModeW = mode(w[0] >> 6);
  si.minLod = float(w[1] & 0xFFF) / 256.0f, si.maxLod = std::max(si.minLod, float((w[1] >> 12) & 0xFFF) / 256.0f);
  si.borderColor = (w[3] >> 30) == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : (w[3] >> 30) == 2 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  si.compareEnable = compare, si.compareOp = VkCompareOp((w[0] >> 12) & 7);
  si.mipLodBias = float(int32_t(w[2] << 18) >> 18) / 256.0f;
  if (const uint32_t ratio = (w[0] >> 9) & 7; most > 1.0f && ((w[2] >> 20) & 3) == 3 && !compare)
    si.anisotropyEnable = VK_TRUE, si.maxAnisotropy = ratio ? std::min(most, float(1u << std::min(ratio, 4u))) : most;
  if (const auto& p = play_sharp::now(); p.on) {
    const bool slanted = ((w[2] >> 20) & 3) == 3 && !compare;
    const float own = si.mipLodBias;
    si.mipLodBias = play_sharp::level_of(p, slanted, own);
    ++play_sharp::g_samplers.made, play_sharp::g_samplers.slanted += slanted, play_sharp::g_samplers.finer += si.mipLodBias != own, play_sharp::g_samplers.own_bias += own != 0.0f;
    log::info("replay: PLAY MODE: sampler kind {}: {:08x} {:08x} {:08x} {:08x}{}: bias {:.2f} (the title's {:.2f}), anisotropy {:.0f}", play_sharp::g_samplers.made.load(), w[0], w[1], w[2], w[3], compare ? " compares" : "", si.mipLodBias, own,
              si.anisotropyEnable ? si.maxAnisotropy : 1.0f);  // (a few dozen kinds a run)
  }
  it->second = vc::make_sampler(si);
  return it->second.sampler;
}
static thread_local bool t_look_only = false, t_has_to = false;  // (lean_known)
bool lean_import(uint64_t a, uint64_t n, bool stores) {  // fully imported ranges are skipped while no import was dropped
  if (!n) return true;
  if (a >> 40) return false;  // no title address
  // (2026-12-24, speed) Whole blocks first: buffers of up to 256 MiB, most of them beginning somewhere else each time (a view into a pool), were gone over import by import for
  // every draw, a quarter of the replay thread's time while the GPU waited for it (exec293).
  if (const int r = vkhost::gpuva::settled(a, n, stores); r >= 0) return r != 0;
  constexpr uint64_t kBlock = vkhost::gpuva::kSettleBlock;
  if (t_look_only && ((a + n) & ~(kBlock - 1)) > ((a + kBlock - 1) & ~(kBlock - 1))) return t_has_to = true, false;
  if (const uint64_t first = (a + kBlock - 1) & ~(kBlock - 1), last = (a + n) & ~(kBlock - 1); first < last && last <= 1ull << 40) {
    bool whole = vkhost::gpuva::settle(first, last - first, stores);
    if (a < first) whole = lean_import(a, first - a, stores) && whole;
    if (a + n > last) whole = lean_import(last, a + n - last, stores) && whole;
    return whole;
  }
  struct Range {
    uint64_t a, n;
    bool stores;  // (for a reader pages may be left out that a store needs)
    bool operator==(const Range&) const = default;
  };
  struct Hash { size_t operator()(const Range& r) const { return size_t(((r.a >> 2) ^ (r.n * 2 + r.stores) * 0x9E3779B97F4A7C15ull) * 0xFF51AFD7ED558CCDull >> 20); } };
  struct Done { uint64_t gen = 0; bool partly = false; uint64_t asked = 0; };  // `partly`: not all of it could be shown when it was last asked for whole
  static std::mutex m;
  static std::unordered_map<Range, Done, Hash> done;
  const uint64_t gen = vkhost::gpuva::import_generation(a, n);
  const uint64_t now = GetTickCount64();
  uint64_t seen = 0, asked = now;
  bool partly = false;
  {
    std::lock_guard g(m);
    // One that could not be had whole (the import budget; its end may be nobody's memory) is asked for again after a second. (2026-12-24: at every 64th use it still
    // took 5% of the submit thread's time in exec287: such a range is up to 4 GiB, thousands of imports to walk past.)
    // Otherwise only what changed of it is.
    if (const auto it = done.find({a, n, stores}); it != done.end()) {
      const bool again = it->second.partly && now - it->second.asked >= 1000 + (a >> 6) % 500;  // (not all in the same frame)
      if (it->second.gen == gen && !again) return !it->second.partly;
      if (!again) seen = it->second.gen, partly = it->second.partly, asked = it->second.asked;
    }
  }
  if (t_look_only) return t_has_to = true, false;
  const bool whole = vkhost::gpuva::ensure_since(a, n, seen, stores) && !partly;
  std::lock_guard g(m);
  if (done.size() > 65536) done.clear();
  done[{a, n, stores}] = {gen, !whole, asked};
  return whole;
}
// (2026-12-29, split_draws.inl) Whether the chip has all of that range already, for a thread that gives nothing to the chip: lean_import would say yes and do nothing.
bool lean_known(uint64_t a, uint64_t n, bool stores) {
  t_look_only = true, t_has_to = false;
  const bool whole = lean_import(a, n, stores);
  t_look_only = false;
  return whole && !t_has_to;
}
bool lean_open_lists() {
  static const bool on = [] { const char* v = std::getenv("GDK_OPEN_LISTS"); return !(v && *v == '0'); }();
  return on;
}
#include "hle/d3d12x/heap_slots.inl"
// (2026-12-26) A T# the program asked for goes into its list. The list was one queue of up to 96, and its front, the OLDEST, had the places in the program's arrays (64 textures, 24
// arrays, 12 volumes). Whoever had met more than 64 textures in the run kept the newest ones as "known, nothing to bind": they read as nothing and were never asked for again. Those
// were the textures of the shot on the screen. Now a shape's list is as long as its array and its newest have the places. What is bound is not asked for while it is used, so
// nothing tells whether the oldest still is: each keeps its place for kLeanOpenStay, and one that was let go wrongly comes back with the program's next wish.
constexpr uint64_t kLeanOpenStay = 1500;  // ms
static std::pair<uint32_t, bool> lean_open_shape(const uint32_t* t) {  // the array it goes to: the instruction's DIM, whole numbers
  const uint32_t type = t[3] >> 28;
  return {type == 10 ? 2u : type == 11 || type == 13 ? 5u : 1u, tsharp_whole(t) != 0};
}
static void lean_open_take(LeanOpen& s, const std::array<uint32_t, 8>& t, size_t kept, uint64_t now) {
  ++s.changes;
  s.open_at.resize(s.open.size(), 0), s.open_place.resize(s.open.size());
  if (!s.let_go.empty()) slot_asked_again(s, lg::lean_open_key(t.data()), now);  // (heap_slots.inl)
  // (2026-12-26) The title puts pictures of different sizes at one address, one after another (the lamps' maps, streamed textures), and a row is found by the address alone
  // (bind_compute_images, lean_open_images): one of another size that comes back was read through the image bound for this one, and never asked for. It leaves the list, so it asks.
  for (size_t k = s.open.size(); k-- > 0;)
    if (const auto& o = s.open[k]; o[0] == t[0] && (((o[1] ^ t[1]) >> 30) || ((o[2] ^ t[2]) & 0x0FFFCFFFu)))
      s.open.erase(s.open.begin() + ptrdiff_t(k)), s.open_at.erase(s.open_at.begin() + ptrdiff_t(k)), s.open_place.erase(s.open_place.begin() + ptrdiff_t(k));
  if (s.lately.size() < 4096) s.lately.insert(lg::lean_open_key(t.data()));
  size_t out = s.open.size();  // the one that leaves its place in the list
  if (const auto at = std::find(s.open.begin(), s.open.end(), t); at != s.open.end()) {
    out = size_t(at - s.open.begin());  // asked for again: among the newest
  } else {
    const auto shape = lean_open_shape(t.data());
    size_t same = 0, oldest = 0;
    for (size_t k = 0; k < s.open.size(); ++k)
      if (lean_open_shape(s.open[k].data()) == shape && !same++) oldest = k;
    const bool full = same >= lg::lean_open_count(shape.first | (s.many ? lg::kLeanMany : 0u), shape.second);
    if (full || s.open.size() >= kept) {
      out = full ? oldest : 0;
      if (now - s.open_at[out] < kLeanOpenStay) { ++s.open_waited; return; }  // (it asks again)
      ++s.open_dropped;
    }
  }
  const LeanOpen::Place place = out < s.open.size() && s.open[out] == t ? s.open_place[out] : LeanOpen::Place{};
  if (out < s.open.size()) s.open.erase(s.open.begin() + ptrdiff_t(out)), s.open_at.erase(s.open_at.begin() + ptrdiff_t(out)), s.open_place.erase(s.open_place.begin() + ptrdiff_t(out));
  s.open.push_back(t), s.open_at.push_back(now), s.open_place.push_back(place);
}
void lean_open_offer(LeanOpen& s, std::span<const std::array<uint32_t, 8>> ts, size_t kept) {
  if (!lean_open_lists()) return;
  const uint64_t now = GetTickCount64();
  for (const auto& t : ts) {
    s.open_at.resize(s.open.size(), 0);
    if (const auto at = std::find(s.open.begin(), s.open.end(), t); at != s.open.end()) s.open_at[size_t(at - s.open.begin())] = now;  // (it keeps its place)
    else lean_open_take(s, t, kept, now);
  }
}
#include "hle/d3d12x/open_age.inl"
// Every 10 s, for a program whose textures do not all have a place: how many different ones it asked for.
static void lean_open_tell(LeanOpen& s, uint32_t pso, uint64_t now) {
  if (!s.told_at) s.told_at = now;
  if (now - s.told_at < 10000) return;
  const uint32_t gone = s.open_dropped - s.told_dropped, waited = s.open_waited - s.told_waited;
  static std::atomic<uint32_t> lines{0};
  if (waited >= 8 || gone >= 32) s.crowded = true;  // (2026-12-26) LeanFacts::many
  if ((gone || waited) && ++lines <= 600)
    log::info("replay: lean: pso {} finds its textures at run time: {} different ones asked for in {:.0f} s, {} in its list; {} made room for others, {} wishes had to wait", pso, s.lately.size(),
              double(now - s.told_at) / 1000, s.open.size(), gone, waited);
  s.told_at = now, s.told_dropped = s.open_dropped, s.told_waited = s.open_waited, s.lately.clear();
}
// The T#s the program's open sites asked for since the last dispatch. An entry counts once it is the same at two looks: the GPU may still be
// writing it. The flag is cleared first, so that an entry made during the look raises it again.
void lean_wanted(LeanOpen& s, uint32_t pso, size_t kept, uint64_t now) {
  using lg::kLeanWanted;
  s.fresh.clear();
  const bool lists = lean_open_lists();
  if (!now) now = GetTickCount64();
  if (!s.want.map) {
    s.want = vc::make_buffer(16 + 32 * lg::kLeanManyWanted, false, true);  // (2026-12-26, speed) cached: it is looked at before every dispatch and draw; so are the two others
    if (s.want.map) std::memset(s.want.map, 0, size_t(s.want.size));
    return;
  }
  auto* const w = static_cast<volatile uint32_t*>(s.want.map);
  if (!w[0]) return;
  w[0] = 0;
  bool left = false;
  const uint32_t places = s.many ? lg::kLeanManyWanted : kLeanWanted;
  for (uint32_t k = 0; k < places; ++k) {
    volatile uint32_t* const e = w + 4 + 8 * k;
    std::array<uint32_t, 8> t;
    for (uint32_t j = 0; j < 8; ++j) t[j] = e[j];
    if (!t[0]) continue;
    // (2026-12-26) The program stores words 1 to 3 and words 4 to 7. When there is something of both, both have arrived: no second look, which is a picture later. (Of 11,543
    // compressed textures in a recorded heap 9,418 name their mips in word 5; the others are looked at twice as before.)
    const bool arrived = lists && (t[3] >> 28) >= 8 && t[1] && (t[4] | t[5] | t[6] | t[7]);
    if (!arrived && t != s.seen[k]) { s.seen[k] = t, left = true; continue; }
    s.seen[k] = {};
    for (uint32_t j = 8; j-- > 0;) e[j] = 0;
    if (lists && (t[3] >> 28) >= 8) {
      lean_open_take(s, t, kept, now);
      if (!s.open.empty() && s.open.back() == t) s.fresh.push_back(t);
    }
    if (lists || (t[3] >> 28) < 8 || std::find(s.open.begin(), s.open.end(), t) != s.open.end()) continue;
    if (s.open.size() >= kept) s.open.erase(s.open.begin()), ++s.open_dropped;
    s.open.push_back(t);
    static std::atomic<uint32_t> told{0};
    if (++told <= 60 || (s.open_dropped && s.open_dropped % 1024 == 1))
      log::info("replay: lean: pso {} image {} found at run time: 0x{:x} {}x{} format {} type {}{}", pso, s.open.size(), tsharp_address(t.data()),
                (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1, ((t[2] >> 14) & 0x3FFF) + 1, (t[1] >> 20) & 0x1FF, t[3] >> 28, s.open_dropped ? ", older ones dropped" : "");
  }
  if (left) w[0] = 1;
  if (lists) lean_open_tell(s, pso, now);
}
const LeanRecords* lean_records(std::span<const uint8_t> code) {
  static constexpr LeanRecords kKnown[] = {{0x7a4955ef77abf889ull, 8, 0x1e0, 14, 20, 3}, {0x99ccac392f3ee6d9ull, 8, 0x1e0, 14, 20, 3}};  // 56236, 56239: the far trees
  static const bool on = [] { const char* v = std::getenv("GDK_TEXTURE_RECORDS"); return !(v && *v == '0'); }();
  if (!on || !lean_open_lists() || code.empty()) return nullptr;
  const uint64_t key = std::strtoull(lean_code_key(code).substr(0, 16).c_str(), nullptr, 16);
  for (const LeanRecords& r : kKnown) if (r.code == key) return &r;
  return nullptr;
}
size_t lean_take_records(LeanOpen& s, const LeanRecords& r, std::span<const uint32_t> records, const std::function<bool(uint32_t, std::array<uint32_t, 8>&)>& texture, size_t kept, uint64_t now) {
  constexpr uint32_t kColumns = 4;
  const size_t words = r.stride / 4, columns = std::min(r.columns, kColumns);
  if (s.fresh.empty() || words < columns || !columns) return 0;
  if (!now) now = GetTickCount64();
  std::set<uint32_t> asked;
  for (const auto& t : s.fresh) asked.insert(lg::lean_open_key(t.data()));
  s.fresh.clear();
  size_t taken = 0;
  for (size_t k = 0, n = std::min<size_t>(records.size() / words, kLeanRecordsMost); k < n; ++k) {
    std::array<std::array<uint32_t, 8>, kColumns> t{};
    std::array<bool, kColumns> there{};
    bool mine = false;
    for (size_t c = 0; c < columns; ++c) {
      there[c] = texture(records[k * words + c], t[c]);
      mine = mine || (there[c] && asked.contains(lg::lean_open_key(t[c].data())));
    }
    for (size_t c = 0; c < columns && mine; ++c) {
      if (!there[c] || std::find(s.open.begin(), s.open.end(), t[c]) != s.open.end()) continue;
      lean_open_take(s, t[c], kept, now);
      taken += s.open.back() == t[c];
    }
  }
  return taken;
}
// The open image table (kLeanOpenRows): `rows` are {key, flags, scale, size}. The multiplier that worked last is tried first.
// (2026-12-27, speed) Whether every one of the first `most` keys gets one of its places when they go in by place, as lean_open_table puts them: told by how many begin where, without a table. With 80 keys and
// more some ten to a hundred multipliers are tried for each list of T#s nobody had seen, and each had the whole table (2 KiB) filled for it. (`next`: the first free place behind those taken.)
static bool lean_open_fits(const uint32_t* keys, size_t most, uint32_t salt) {
  using namespace lifter::gfx10;
  static_assert(kLeanOpenProbes == 3 && kLeanOpenRows == 128);
  std::array<uint8_t, kLeanOpenRows> begin{};
  for (size_t k = 0; k < most; ++k) if (++begin[(keys[k] * salt) >> 25] > kLeanOpenProbes) return false;
  uint32_t next = 0;
  for (uint32_t a = 0; a < kLeanOpenRows - 2; ++a) {
    if (!begin[a]) continue;
    next = std::max(next, a) + begin[a];
    if (next - a > kLeanOpenProbes) return false;
  }
  bool taken[4] = {next > 126, next > 127, begin[0] > 0, begin[0] > 1 || begin[1] > 0};  // places 126, 127, 0, 1: the last ones go on at the front
  for (uint32_t a = 0; a < 2; ++a)
    for (uint32_t n = begin[126 + a]; n; --n) {
      uint32_t p = a;
      while (p < a + 3 && taken[p]) ++p;
      if (p == a + 3) return false;
      taken[p] = true;
    }
  return true;
}
static void lean_open_table(LeanOpen& s, const std::vector<std::array<uint32_t, 4>>& rows, LeanOpenTable& to, bool quick);
static void lean_open_table(LeanOpen& s, const std::vector<std::array<uint32_t, 4>>& rows, LeanOpenTable& to) {
  static const bool quick = [] { const char* v = std::getenv("GDK_OPEN_FITS"); return !(v && *v == '0'); }();  // GDK_OPEN_FITS=0: a table for each multiplier, as before
  lean_open_table(s, rows, to, quick);
}
static void lean_open_table(LeanOpen& s, const std::vector<std::array<uint32_t, 4>>& rows, LeanOpenTable& to, bool quick) {
  using namespace lifter::gfx10;
  uint32_t lost = 0;
  // (2026-12-26) The rows go in by their place, not as listed. As listed hardly a multiplier takes more than 72 of them (tried with these 64: 45 % of the lists of 72, 5 % of 80,
  // none of 88 and more), so every dispatch went through all 64 and still left 4 to 11 images out, which its program then reads as nothing and asks for again. By place: all lists of 72,
  // 99 % of 80, 80 % of 88. Where none fits, the end of the list stays out, eight at a time: the longest known, and what has a place of its own. The program looks at all
  // three places in any case. GDK_OPEN_ORDER=0: as before.
  static const bool by_place = [] { const char* v = std::getenv("GDK_OPEN_ORDER"); return !(v && *v == '0'); }();
  size_t most = std::min<size_t>(rows.size(), kLeanOpenRows);
  uint32_t left = 0;  // (quick, and no multiplier fits) the one the search has come to; the table is made with the one before
  if (quick && by_place) {
    std::array<uint32_t, kLeanOpenRows> keys;
    for (size_t k = 0; k < most; ++k) keys[k] = rows[k][0];
    for (int attempt = 0; !lean_open_fits(keys.data(), most, s.open_salt);) {
      const uint32_t tried = std::exchange(s.open_salt, (s.open_salt * 0x2545F491u + 0x9E3779B9u) | 1u);
      if (++attempt < 64) continue;
      if (most <= 64) { left = std::exchange(s.open_salt, tried); break; }
      attempt = 0, most -= 8;
    }
  }
  for (int attempt = 0;; ++attempt) {
    if (attempt == 64) {
      if (!by_place || most <= 64) return;
      attempt = 0, most -= 8;
    }
    to.fill(0);
    for (uint32_t k = 0; k < kLeanOpenRows; ++k) to[4 * (1 + k) + 1] = ~0u;
    to[0] = s.open_salt, to[1] = uint32_t(rows.size()), lost = 0;
    std::array<uint8_t, kLeanOpenRows + 1> begins{};
    std::array<uint8_t, kLeanOpenRows> order{};
    if (by_place) {
      for (size_t k = 0; k < most; ++k) ++begins[((rows[k][0] * s.open_salt) >> 25) + 1];
      for (uint32_t k = 0; k < kLeanOpenRows; ++k) begins[k + 1] = uint8_t(begins[k + 1] + begins[k]);
      for (size_t k = 0; k < most; ++k) order[begins[(rows[k][0] * s.open_salt) >> 25]++] = uint8_t(k);
    }
    for (size_t k = 0; k < most; ++k) {
      const auto& r = rows[by_place ? size_t(order[k]) : k];
      const uint32_t at = (r[0] * s.open_salt) >> 25;
      uint32_t n = 0;
      while (n < kLeanOpenProbes && to[4 * (1 + ((at + n) & (kLeanOpenRows - 1)))]) ++n;
      if (n == kLeanOpenProbes) { ++lost; continue; }
      std::copy(r.begin(), r.end(), to.begin() + 4 * (1 + ((at + n) & (kLeanOpenRows - 1))));
    }
    if (!lost) return;
    if (left) return void(s.open_salt = left);
    s.open_salt = (s.open_salt * 0x2545F491u + 0x9E3779B9u) | 1u;
  }
}
static std::string lean_open_places_check();
std::string lean_open_table_check(std::array<double, 2>& us) {
  uint64_t x = 88172645463325252ull;
  const auto random = [&] { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return uint32_t(x >> 32); };
  LeanOpen a, b;
  static LeanOpenTable one, other;
  std::vector<std::array<uint32_t, 4>> rows;
  us = {};
  size_t lists = 0;
  for (uint32_t round = 0; round < 3000; ++round) {
    rows.resize(round % 8 ? 60 + random() % 69 : random() % 129);
    const bool alike = round % 50 == 3;  // keys that stand in each other's way whatever they are multiplied with
    for (auto& r : rows) r = {alike ? random() % 24 : random(), random(), random(), random()};
    if (round % 97 == 5) a.open_salt = b.open_salt = random() | 1u;
    const auto t0 = std::chrono::steady_clock::now();
    lean_open_table(a, rows, one, false);
    const auto t1 = std::chrono::steady_clock::now();
    lean_open_table(b, rows, other, true);
    const auto t2 = std::chrono::steady_clock::now();
    if (one != other || a.open_salt != b.open_salt) return std::format("list {} of {} keys: another table", round, rows.size());
    if (rows.size() >= 80 && rows.size() <= 96 && !alike) us[0] += std::chrono::duration<double, std::micro>(t1 - t0).count(), us[1] += std::chrono::duration<double, std::micro>(t2 - t1).count(), ++lists;
  }
  for (double& v : us) v /= double(std::max<size_t>(1, lists));
  return lean_open_places_check();
}

// (2026-12-29, speed) Each draw whose list of textures is another one has such a table made: up to 96 images were looked for one after the other among up to 75 rows, and each key among those that have a place
// already, some 10,000 comparisons, a good part of the 22 us such a draw took to be bound in the running scene. Now by small tables of places. The same tables. GDK_OPEN_PLACES=0: as before.
static int g_open_places = -1;  // (the self-test) 0 off, 1 on, -1 as the environment has it
struct OpenPlaces {
  static constexpr uint32_t kRows = 512, kKeys = 256;
  std::array<uint16_t, kRows> row{};  // the first row that begins with a word, + 1
  std::array<uint8_t, kKeys> key{};   // the place of a key among those listed, + 1
  bool on = false;
  explicit OpenPlaces(const LeanRows& in) {
    static const bool v = [] { const char* e = std::getenv("GDK_OPEN_PLACES"); return !(e && *e == '0'); }();
    if (!(on = (g_open_places < 0 ? v : g_open_places != 0) && in.count <= kRows / 2)) return;
    for (uint32_t i = 0; i < in.count; ++i) if (uint16_t& at = at_row(in, in.rows[size_t(i) * 4]); !at) at = uint16_t(i + 1);
  }
  uint16_t& at_row(const LeanRows& in, uint32_t word) {
    uint32_t at = word * 0x9E3779B1u >> 23;
    while (row[at] && in.rows[size_t(row[at] - 1u) * 4] != word) at = (at + 1) % kRows;
    return row[at];
  }
  uint32_t row_of(const LeanRows& in, uint32_t word) { const uint16_t at = at_row(in, word); return at ? at - 1u : in.count; }
  uint8_t& at_key(const std::vector<std::array<uint32_t, 4>>& listed, uint32_t word) {
    uint32_t at = word * 0x9E3779B1u >> 24;
    while (key[at] && listed[key[at] - 1u][0] != word) at = (at + 1) % kKeys;
    return key[at];
  }
};
static_assert(lifter::gfx10::kLeanOpenRows * 3 / 4 < OpenPlaces::kKeys / 2);
void lean_open_images(LeanOpen& s, std::span<const std::array<uint32_t, 8>> images, const LeanRows& in, LeanOpenTable& to, std::vector<LeanOpenView>& views, const OpenRows* kept) {
  using namespace lifter::gfx10;
  OpenPlaces places(in);
  static thread_local std::vector<std::array<uint32_t, 4>> rows;
  rows.clear(), views.clear();
  uint32_t used[2][6] = {};
  const bool lists = lean_open_lists();
  for (size_t n = 0; n < images.size(); ++n) {
    const auto& t = images[n];
    bool no_place = false;
    if (rows.size() >= kLeanOpenRows * 3 / 4) break;  // (a fuller table finds no multiplier)
    const uint32_t key = lean_open_key(t.data()), type = t[3] >> 28;
    uint8_t* const listed = places.on ? &places.at_key(rows, key) : nullptr;
    if (listed ? *listed != 0 : std::any_of(rows.begin(), rows.end(), [&](const auto& r) { return r[0] == key; })) continue;
    std::array<uint32_t, 4> r = {key, ~0u, 0, 0};
    uint32_t i = places.on ? places.row_of(in, t[0]) : 0;
    while (i < in.count && in.rows[size_t(i) * 4] != t[0]) ++i;
    const size_t at = kept && n < s.open.size() ? s.open.size() - 1 - n : SIZE_MAX;  // its place in the list
    const bool own = i < in.count, other = !own && at < s.open.size() && kept->flags[at] != OpenRows::kApart;
    do {
      if (!own && !other) break;
      const uint32_t flags = own ? in.rows[size_t(i) * 4 + 2] : kept->flags[at], kind = (flags >> 1) & 7, dim = kind == 1 ? 2u : kind == 2 ? 5u : 1u;
      const VkImageView view = own ? in.sampled[i] : kept->views[at];
      const bool integers = flags & 1;
      if (!view || kind != (type == 10 ? 1u : type == 11 || type == 13 ? 2u : 0u) || (kind && ((t[4] >> 16) & 0x1FFF))) break;
      if (used[integers][dim] >= lean_open_count(dim, integers)) { no_place = lists; break; }  // (2026-12-26) no row either: the program asks for it, and it becomes one of the newest
      const bool depth = own && std::find(in.depth.begin(), in.depth.end(), i) != in.depth.end();
      const uint32_t sx = (flags >> 16) & 255, sy = flags >> 24, level = lean_row_level(t.data(), flags), select = t[3] & 0xFFF;
      r[1] = used[integers][dim] | dim << 12 | (integers ? 256u : 0u) | (depth ? 1024u : 0u) | (!(flags & (128 | kRowUsualOrder)) && select != LeanFacts::kLeanIdentity ? 512u | select << 16 : 0u);
      r[2] = (sx ? sx : 256u) | (sy ? sy : 256u) << 16;
      r[3] = (std::max(1u, ((((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1u) >> level) - 1) | (std::max(1u, (((t[2] >> 14) & 0x3FFF) + 1u) >> level) - 1) << 16;
      views.push_back({dim, integers, used[integers][dim]++, view});
    } while (false);
    if (!no_place) {
      rows.push_back(r);
      if (listed) *listed = uint8_t(rows.size());
    }
  }
  lean_open_table(s, rows, to);
}
static std::string lean_open_places_check() {  // the tables by places and by comparing one after the other: the same, for lists with T#s that come twice, rows without a view, more images than rows
  uint64_t x = 0x2545F4914F6CDD1Dull;
  const auto random = [&](uint32_t n) { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return uint32_t(x >> 32) % n; };
  LeanOpen a, b;
  static LeanOpenTable one, other;
  std::vector<LeanOpenView> one_views, other_views;
  std::array<double, 2> us{};
  size_t timed = 0;
  std::string wrong;
  for (uint32_t round = 0; round < 1500 && wrong.empty(); ++round) {
    const bool usual = round % 3 == 0;  // as a surface's draw has them
    const uint32_t many = usual ? 75 : random(round % 50 ? 130 : 300), named = usual ? 170 : random(200), words = usual ? 4000 : 1 + random(200);
    std::vector<uint32_t> rows(size_t(many) * 4), depth;
    std::vector<VkImageView> views(many);
    for (uint32_t i = 0; i < many; ++i) {
      rows[size_t(i) * 4] = usual ? 7 * i : random(words), rows[size_t(i) * 4 + 2] = random(8) ? 0u : random(3) << 1 | random(2) | random(256) << 16;
      if (random(8)) views[i] = reinterpret_cast<VkImageView>(uintptr_t(0x1000 + i));
      if (!random(16)) depth.push_back(i);
    }
    std::vector<std::array<uint32_t, 8>> images(named);
    for (auto& t : images) t = {usual ? 7 * random(90) : random(words), 56u << 20 | random(4) << 30, 63u | 63u << 14, 0xFACu | (random(8) ? 9u : 10u + random(4)) << 28, random(8) ? 0u : random(2) << 16, 0, 0, 0};
    LeanRows in;
    in.rows = rows.data(), in.count = many, in.sampled = views, in.storage = views, in.depth = depth;
    if (round % 97 == 5) a.open_salt = b.open_salt = random(~0u) | 1u;
    const auto t0 = std::chrono::steady_clock::now();
    g_open_places = 0, lean_open_images(a, images, in, one, one_views);
    const auto t1 = std::chrono::steady_clock::now();
    g_open_places = 1, lean_open_images(b, images, in, other, other_views);
    const auto t2 = std::chrono::steady_clock::now();
    if (usual) us[0] += std::chrono::duration<double, std::micro>(t1 - t0).count(), us[1] += std::chrono::duration<double, std::micro>(t2 - t1).count(), ++timed;
    const bool same = one == other && a.open_salt == b.open_salt && std::equal(one_views.begin(), one_views.end(), other_views.begin(), other_views.end(), [](const LeanOpenView& v, const LeanOpenView& w) {
      return v.dim == w.dim && v.integers == w.integers && v.element == w.element && v.view == w.view;
    });
    if (!same) wrong = std::format("images by their places, list {} ({} images, {} rows): another table", round, named, many);
  }
  g_open_places = -1;
  std::printf("  table of images found at run time: %.1f us by comparing one after the other, %.1f by places (GDK_OPEN_PLACES)\n", us[0] / double(std::max<size_t>(1, timed)), us[1] / double(std::max<size_t>(1, timed)));
  return wrong;
}
// ---- (2026-12-26) the form with the larger arrays (LeanFacts::many) ----
bool lean_many_form(const lg::LeanProgram& p) {
  for (const auto& b : p.bindings) if (b.kind == lg::LeanBinding::open_table) return (b.index & lg::kLeanMany) != 0;
  return false;
}
#include "hle/d3d12x/many_textures.inl"
static bool lean_many_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_MANY_TEXTURES"); return !(v && *v == '0'); }();
  return on && lean_open_lists();
}
bool lean_many_listed(std::span<const uint8_t> code) {
  return lean_many_on() && !code.empty() && std::binary_search(std::begin(kManyTextures), std::end(kManyTextures), std::strtoull(lean_code_key(code).substr(0, 16).c_str(), nullptr, 16));
}
bool lean_many_wanted(LeanOpen& s, std::span<const uint8_t> code) {
  if (!s.has_open || !lean_many_on()) return false;
  if (s.crowded) return true;
  if (!s.listed) s.listed = lean_many_listed(code);
  return *s.listed;
}
const LeanManyMade& lean_many_images(LeanOpen& s, const LeanRows& in, LeanManyTables& kept, const LeanSeen* seen, bool* alike, const OpenRows* list) {
  using namespace lifter::gfx10;
  // the rows of the images by the first word of their T#s: every image of the list was looked for among all rows, up to 640 among 1,024 here
  constexpr uint32_t kPlaces = 4096;
  static thread_local std::vector<uint16_t> first;
  static thread_local std::vector<std::array<uint32_t, 4>> rows;  // {key, flags, scale, size}
  static thread_local std::vector<LeanOpenView> views;
  first.assign(kPlaces, 0), rows.clear(), views.clear();
  const auto place_of = [](uint32_t word) { return (word * 0x9E3779B1u) >> 20; };
  for (uint32_t i = 0; i < std::min(in.count, kPlaces / 2); ++i) {
    uint32_t at = place_of(in.rows[size_t(i) * 4]);
    while (first[at] && in.rows[size_t(first[at] - 1) * 4] != in.rows[size_t(i) * 4]) at = (at + 1) % kPlaces;
    if (!first[at]) first[at] = uint16_t(i + 1);
  }
  if (alike) *alike = true;
  uint32_t used[2][6] = {};
  for (size_t n = s.open.size(); n-- > 0 && rows.size() < kLeanManyListed;) {  // the newest first: they have the places
    const auto& t = s.open[n];
    const uint32_t type = t[3] >> 28;
    std::array<uint32_t, 4> r = {lean_open_key(t.data()), ~0u, 0, 0};
    uint32_t flags = 0;
    VkImageView view = VK_NULL_HANDLE;
    bool depth = false;
    if (!seen || !(*seen)(t, flags, view)) {
      if (alike) *alike = false;
      uint32_t at = place_of(t[0]);
      while (first[at] && in.rows[size_t(first[at] - 1) * 4] != t[0]) at = (at + 1) % kPlaces;
      if (const uint32_t i = first[at] - 1u; first[at]) flags = in.rows[size_t(i) * 4 + 2], view = in.sampled[i], depth = std::find(in.depth.begin(), in.depth.end(), i) != in.depth.end();
      else if (list && list->flags[n] != OpenRows::kApart) flags = list->flags[n], view = list->views[n];  // (2026-12-27)
    }
    if (view) {  // (as lean_open_images)
      const uint32_t kind = (flags >> 1) & 7, dim = kind == 1 ? 2u : kind == 2 ? 5u : 1u;
      const bool integers = flags & 1;
      if (kind == (type == 10 ? 1u : type == 11 || type == 13 ? 2u : 0u) && !(kind && ((t[4] >> 16) & 0x1FFF))) {
        const uint32_t index = used[integers][dim];
        if (index >= lean_open_count(dim | kLeanMany, integers)) continue;  // no row either: the program asks for it, and it becomes one of the newest
        const uint32_t sx = (flags >> 16) & 255, sy = flags >> 24, level = lean_row_level(t.data(), flags), select = t[3] & 0xFFF;
        r[1] = (index & 255u) | (index >> 8) << 28 | dim << 12 | (integers ? 256u : 0u) | (depth ? 1024u : 0u) |
               (!(flags & (128 | kRowUsualOrder)) && select != LeanFacts::kLeanIdentity ? 512u | select << 16 : 0u);
        r[2] = (sx ? sx : 256u) | (sy ? sy : 256u) << 16;
        r[3] = (std::max(1u, ((((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1u) >> level) - 1) | (std::max(1u, (((t[2] >> 14) & 0x3FFF) + 1u) >> level) - 1) << 16;
        views.push_back({dim, integers, used[integers][dim]++, view});
      }
    }
    rows.push_back(r);
  }
  uint64_t key = rows.size() * 0x9E3779B97F4A7C15ull ^ reinterpret_cast<uintptr_t>(&s);
  if (!rows.empty()) key ^= gdk::quick_hash({reinterpret_cast<const uint8_t*>(rows.data()), rows.size() * sizeof rows[0]});
  for (const LeanOpenView& v : views) key = (key ^ uint64_t(reinterpret_cast<uintptr_t>(v.view))) * 0xFF51AFD7ED558CCDull, key ^= key >> 29;
  if (const auto it = kept.of.find(key); it != kept.of.end()) return *it->second;
  auto made = std::make_unique<LeanManyMade>();
  LeanManyTable& to = made->words;
  to.fill(0);
  for (uint32_t k = 0; k < kLeanManyRows; ++k) to[4 * (1 + kLeanManyBuckets + k)] = ~0u;
  size_t most = rows.size();
  static thread_local std::vector<uint16_t> places;
  places.resize(most);
  for (int attempt = 0;; ++attempt) {
    if (attempt == 64) attempt = 0, most -= std::min<size_t>(most, 32);  // (the end of the list stays out: the longest known)
    std::array<uint8_t, kLeanManyBuckets> in_bucket{};
    bool fits = true;
    for (size_t k = 0; k < most && fits; ++k) {
      const uint32_t p = rows[k][0] * s.many_salt, a = p >> 24, b = (p >> 16) & 255, c = in_bucket[a] <= in_bucket[b] ? a : b;
      if (fits = in_bucket[c] < 4; fits) places[k] = uint16_t(4 * c + in_bucket[c]++);
    }
    if (fits) break;
    s.many_salt = (s.many_salt * 0x2545F491u + 0x9E3779B9u) | 1u;
  }
  to[0] = s.many_salt, to[1] = uint32_t(rows.size());
  for (size_t k = 0; k < most; ++k) {
    to[4 + places[k]] = rows[k][0];
    std::copy(rows[k].begin() + 1, rows[k].end(), to.begin() + 4 * (1 + kLeanManyBuckets + places[k]));
  }
  made->views = views;
  if (kept.of.size() >= 64) kept.of.clear(), ++kept.cleared;  // (20 KiB each)
  return *(kept.of[key] = std::move(made));
}
void lean_trace_map(const lg::LeanProgram& p, size_t instructions) {
  const auto dir = vc::pipeline_store_dir();
  if (p.trace.empty() || dir.empty()) return;
  std::error_code ec;
  std::filesystem::create_directories(dir / "trace", ec);
  if (std::FILE* f = _wfopen((dir / "trace" / std::format("{}_{}.txt", instructions, p.bindings.size())).c_str(), L"wb")) std::fwrite(p.trace.data(), 1, p.trace.size(), f), std::fclose(f);
}
// GDK_PIXEL_TRACE (lean_traced): every 4 s (GDK_PIXEL_TRACE_MS) of draws the pixels' values go to <GDK_CAPTURE_DIR>/trace/<instructions>_pso<pso>_<seconds>.bin: uint32 pixels, bytes of
// a slot, instructions, pso, then the slots. A frame may still be writing: slots without kLeanTraceDone are to be left out.
void lean_trace(LeanOpen& s, uint32_t pso, uint32_t instructions) {
  using namespace lg;
  if (!s.want_memory.map || s.want_memory.size < kLeanTraceAt + uint64_t(kLeanTraceSlot) * kLeanTraceSlots) {
    s.want_memory = vc::make_buffer(kLeanTraceAt + uint64_t(kLeanTraceSlot) * kLeanTraceSlots);
    if (s.want_memory.map) std::memset(s.want_memory.map, 0, size_t(s.want_memory.size)), log::info("pixel trace: pso {} ({} instructions) keeps its values", pso, instructions);
    s.traced_at = GetTickCount64();
    return;
  }
  auto* const w = static_cast<volatile uint32_t*>(s.want_memory.map);
  const uint64_t now = GetTickCount64();
  static const uint64_t every = [] { const char* v = std::getenv("GDK_PIXEL_TRACE_MS"); return v ? std::strtoull(v, nullptr, 10) : 4000ull; }();
  if (!w[2] || now - s.traced_at < every || s.traces >= 60) return;
  s.traced_at = now, ++s.traces;
  const uint32_t asked = w[2], n = std::min(asked, kLeanTraceSlots);
  static const uint64_t start = GetTickCount64();
  static const std::filesystem::path dir = [] { const char* d = std::getenv("GDK_CAPTURE_DIR"); return std::filesystem::path(d && *d ? d : ".") / "trace"; }();
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const uint32_t head[4] = {n, kLeanTraceSlot, instructions, pso};
  auto* const at = static_cast<uint8_t*>(s.want_memory.map) + kLeanTraceAt;
  if (std::FILE* f = _wfopen((dir / std::format("{}_pso{}_{:05}.bin", instructions, pso, (now - start) / 1000)).c_str(), L"wb"))
    std::fwrite(head, 4, 4, f), std::fwrite(at, kLeanTraceSlot, n, f), std::fclose(f);
  std::memset(at, 0, size_t(kLeanTraceSlot) * n);
  w[2] = 0;
}
// The pieces of title memory the program's open buffers asked for since the last look. (The GPU may write the list meanwhile: a piece that gets lost
// is asked for again.)
// (2026-12-25) What one compute program found, or the tree builder wrote, the others may read at once. Each program asked for its pieces by itself, a tree's node at a
// time and 64 a dispatch, and until it had them all its rays met zeros: at two or three frames a second a film's shot was over first. GDK_SHARED_PIECES=0: as before.
// (2026-12-26) At 4,096 pieces the list took no more, and nothing ever left it, not even memory the title had long taken away. A session had named 3,072 a minute after its
// start; ten minutes later pipeline 36 had to find 1,024 pieces by itself, was full as well, and from then on a new mesh's tree was neither kept for the GPU nor known as written. What the
// title has taken away is forgotten now (every two seconds), and there is room for four times as many. GDK_FORGET_PIECES=0: the old list, with its end at 4,096.
bool forget_pieces() { static const bool on = [] { const char* v = std::getenv("GDK_FORGET_PIECES"); return !(v && *v == '0'); }(); return on; }
struct SharedPieces {
  std::mutex m;
  std::vector<uint32_t> list;
  std::vector<bool> has = std::vector<bool>(1u << 19);
  std::vector<bool> kept = std::vector<bool>(1u << 19);  // found at run time or stored to, not only a source of the tree builder
  std::atomic<uint32_t> n{0};
  uint64_t refused = 0, forgotten = 0;
  void add(uint32_t piece, bool source = false) {
    std::lock_guard g(m);
    if (piece >= has.size()) return;
    if (has[piece]) return source ? void() : void(kept[piece] = true);
    if (list.size() >= (forget_pieces() ? 16384u : 4096u)) return ++refused, void();
    has[piece] = true, kept[piece] = !source, list.push_back(piece), n = uint32_t(list.size());
  }
  std::vector<uint32_t> all() { std::lock_guard g(m); return list; }
  std::vector<uint32_t> all(bool sources) {
    std::lock_guard g(m);
    std::vector<uint32_t> some;
    for (const uint32_t p : list) if (kept[p] != sources) some.push_back(p);
    return some;
  }
  bool holds(uint32_t piece) { std::lock_guard g(m); return piece < has.size() && has[piece]; }
  void forget_gone() {
    std::vector<uint32_t> gone = all();  // (gpuva's lock is not taken under this one)
    std::erase_if(gone, [](uint32_t p) { return !vkhost::gpuva::taken_away(uint64_t(p) << 21, 2u << 20); });
    std::lock_guard g(m);
    for (const uint32_t p : gone) has[p] = kept[p] = false;
    if (!gone.empty()) std::erase_if(list, [&](uint32_t p) { return !has[p]; });
    n = uint32_t(list.size()), forgotten += gone.size();
    static uint64_t told = 0;
    if (const uint64_t now = GetTickCount64(); now - told > 30000)
      told = now, log::info("replay: lean: {} pieces of title memory found at run time or named by the tree builder ({} only as its sources); {} more forgotten since the start, the title had taken them away; {} refused", list.size(),
                            std::count_if(list.begin(), list.end(), [&](uint32_t p) { return !kept[p]; }), forgotten, refused);
  }
};
SharedPieces& shared_pieces() { static SharedPieces& p = *new SharedPieces; return p; }
bool shared_pieces_on() { static const bool on = [] { const char* v = std::getenv("GDK_SHARED_PIECES"); return !(v && *v == '0'); }(); return on; }
void lean_share(uint32_t piece, bool source) { shared_pieces().add(piece, source); }
bool lean_shared(uint32_t piece) { return shared_pieces().holds(piece); }
// The 2 MiB pieces of title memory that pairs of these words name as 64-bit addresses.
// (2026-12-27, speed) What was said of a page of 64 KiB stands while nothing changes there, half a second at most. Sixteen KiB behind each address of a tree builder's pass were read for such pairs, and small
// numbers behind each other look like one: hundreds of addresses that are nobody's, each asked for under three locks and in two lists, at every one of its dispatches. GDK_DISPATCH_COST=0: so again.
static bool target_there(uint64_t page, bool stores) {
  static const bool keep = [] { const char* v = std::getenv("GDK_DISPATCH_COST"); return !(v && *v == '0'); }();
  const auto look = [&] { return vkhost::gpuva::mirrored(reinterpret_cast<const void*>(page), 4) || lean_import(page, 0x10000, stores); };
  if (!keep) return look();
  struct Said { uint64_t page = ~0ull, gen = 0, at = 0; bool there = false; };
  static thread_local std::vector<Said> said(8192);
  const uint64_t gen = vkhost::gpuva::import_generation(page, 0x10000), now = GetTickCount64();  // (read before the look)
  Said& s = said[size_t(((page >> 16) * 2 + stores) * 0x9E3779B97F4A7C15ull >> 51)];
  if (s.page != (page | uint64_t(stores)) || s.gen != gen || now - s.at >= 500) s = {page | uint64_t(stores), gen, now, look()};
  return s.there;
}
void lean_targets(std::span<const uint32_t> w, std::vector<uint32_t>& pieces, bool stores) {
  for (size_t k = 0; k + 1 < w.size(); ++k) {
    if (!w[k + 1] || w[k + 1] >= 0x40 || (w[k] & 3)) continue;  // (title memory; the builder's counts and flags rarely look like it, and are no memory then)
    const uint64_t a = uint64_t(w[k + 1]) << 32 | w[k];
    const uint32_t piece = uint32_t(a >> 21);
    if (std::find(pieces.begin(), pieces.end(), piece) != pieces.end()) continue;
    if (!target_there(a & ~0xFFFFull, stores)) continue;
    pieces.push_back(piece);
  }
}
bool lean_stores_to(LeanOpen& s, uint32_t piece) {
  const uint64_t now = GetTickCount64();
  s.stored_at.resize(s.stored.size(), now);
  auto it = std::lower_bound(s.stored.begin(), s.stored.end(), piece);
  if (it != s.stored.end() && *it == piece) return s.stored_at[size_t(it - s.stored.begin())] = now, false;
  if (s.stored.size() >= kLeanPiecesKept) {
    if (!forget_pieces()) return false;
    // Those the title has taken away go, and then the ones named longest ago, a quarter of all: a target is named again before its program runs (lean_exec.inl), so nothing is lost with them.
    std::vector<std::pair<uint64_t, uint32_t>> order;
    for (size_t k = 0; k < s.stored.size(); ++k) order.push_back({vkhost::gpuva::taken_away(uint64_t(s.stored[k]) << 21, 2u << 20) ? 0ull : s.stored_at[k], s.stored[k]});
    std::sort(order.begin(), order.end());
    size_t go = 0;
    while (go < order.size() && (!order[go].first || go < kLeanPiecesKept / 4)) ++go;
    order.erase(order.begin(), order.begin() + go);
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    s.stored.clear(), s.stored_at.clear();
    for (const auto& [at, p] : order) s.stored.push_back(p), s.stored_at.push_back(at);
    static std::atomic<uint64_t> told{0};
    if (const uint64_t n = ++told; n <= 8 || (n & (n - 1)) == 0) log::info("replay: lean: a program stored to {} pieces of title memory: the {} longest not named are let go (#{})", kLeanPiecesKept, go, n);
    it = std::lower_bound(s.stored.begin(), s.stored.end(), piece);
  }
  const size_t at = size_t(it - s.stored.begin());
  s.stored.insert(it, piece), s.stored_at.insert(s.stored_at.begin() + at, now);
  return true;
}
struct OpenStores {
  std::mutex m;
  std::vector<uint32_t> pieces;
  std::filesystem::path file;
  static bool on() { static const bool v = [] { const char* e = std::getenv("GDK_OPEN_STORES"); return !(e && *e == '0'); }(); return v; }
  OpenStores() {
    const auto d = vc::pipeline_store_dir();
    if (d.empty() || !on()) return;
    file = d / "programs" / "lean" / "open_stores.txt";
    if (std::FILE* f = _wfopen(file.c_str(), L"rb")) {
      for (unsigned p = 0; pieces.size() < 32 && std::fscanf(f, "%x", &p) == 1;) if (p && p < (1u << 19)) pieces.push_back(p);
      std::fclose(f);
      log::info("replay: lean: {} pieces of title memory known from earlier runs as stored to by descriptors found at run time", pieces.size());
    }
  }
};
OpenStores& open_stores() { static OpenStores& o = *new OpenStores; return o; }
void open_store_found(uint32_t piece) {
  if (!OpenStores::on()) return;
  OpenStores& o = open_stores();
  std::lock_guard g(o.m);
  if (o.pieces.size() >= 32 || std::find(o.pieces.begin(), o.pieces.end(), piece) != o.pieces.end()) return;
  o.pieces.push_back(piece);
  if (o.file.empty()) return;
  if (std::FILE* f = _wfopen(o.file.c_str(), L"ab")) std::fprintf(f, "%x\n", piece), std::fclose(f);
}
void open_stores_known(LeanOpen& s) {
  if (!OpenStores::on()) return;
  static thread_local std::vector<uint32_t> all;
  static thread_local std::unordered_map<const LeanOpen*, std::pair<uint64_t, size_t>> looked;  // ten times a second, and when there are more
  all.clear();
  {
    OpenStores& o = open_stores();
    std::lock_guard g(o.m);
    auto& [at, n] = looked[&s];
    const uint64_t now = GetTickCount64();
    if (n == o.pieces.size() && now - at < 100) return;
    at = now, n = o.pieces.size();
    for (const uint32_t p : o.pieces) for (uint32_t k = 0; k < 3; ++k) if (std::find(all.begin(), all.end(), p + k) == all.end()) all.push_back(p + k);
  }
  for (const uint32_t p : all)
    if (!std::binary_search(s.stored.begin(), s.stored.end(), p) && !vkhost::gpuva::taken_away(uint64_t(p) << 21, 2u << 20)) lean_stores_to(s, p);
}
void lean_wanted_memory(LeanOpen& s, uint32_t pso) {
  using lg::kLeanMemoryWanted;
  if (!s.want_memory.map) {
    s.want_memory = vc::make_buffer(16 + 4 * kLeanMemoryWanted, false, true);
    if (s.want_memory.map) std::memset(s.want_memory.map, 0, size_t(s.want_memory.size));
    return;
  }
  auto* const w = static_cast<volatile uint32_t*>(s.want_memory.map);
  if (!w[0]) return;
  w[0] = 0;
  for (uint32_t k = 0; k < kLeanMemoryWanted; ++k) {
    const uint32_t n = w[4 + k];
    if (!n) continue;
    w[4 + k] = 0;
    const uint32_t piece = (n - 1) & 0x7FFFF;
    const bool put = (n - 1) & 0x80000;  // it stores there
    auto& kept = put ? s.stored : s.pieces;
    if ((n - 1) >> 20) continue;
    if (put) {
      if (!lean_stores_to(s, piece)) continue;
      open_store_found(piece);
    } else {
      if (const auto at = std::find(kept.begin(), kept.end(), piece); at != kept.end()) {  // (2026-12-26) asked for again: it had no window (memory_windows.inl). Now it is the newest
        std::rotate(at, at + 1, kept.end());
        continue;
      }
      if (kept.size() >= kLeanPiecesKept && forget_pieces()) {  // the ones all compute programs share are marked for it anyway; of the others the oldest quarter goes
        const bool shared = s.shares && !s.asks && shared_pieces_on();
        std::erase_if(kept, [&](uint32_t p) { return (shared && lean_shared(p)) || vkhost::gpuva::taken_away(uint64_t(p) << 21, 2u << 20); });
        if (kept.size() > kLeanPiecesKept / 4 * 3) kept.erase(kept.begin(), kept.begin() + kLeanPiecesKept / 4);
      }
      if (kept.size() >= kLeanPiecesKept) continue;
      kept.push_back(piece);
    }
    if (s.shares || put) shared_pieces().add(piece);
    static std::atomic<uint32_t> told{0}, told_puts{0};
    if (++(put ? told_puts : told) <= 60 || (kept.size() >= 8 && !(kept.size() & (kept.size() - 1)))) log::info("replay: lean: pso {} memory {} {} at run time: 0x{:x}", pso, kept.size(), put ? "stored to, found" : "found", uint64_t(piece) << 21);
  }
}
#include "hle/d3d12x/memory_windows.inl"

VkDescriptorBufferInfo lean_open_samplers(LeanSamplerTable& to, std::vector<VkSampler>& samplers) {
  using namespace lifter::gfx10;
  static std::mutex m;
  std::lock_guard lock(m);
  static vc::Buffer want;
  static std::vector<std::array<uint32_t, 4>> known;  // element 0: linear, clamped to the edge, all levels; what an S# without a row takes meanwhile
  static LeanSamplerTable table{};
  static std::array<std::array<uint32_t, 4>, kLeanSamplersWanted> seen{};
  if (!want.map) {
    want = vc::make_buffer(16 + 16 * kLeanSamplersWanted, false, true);
    if (want.map) std::memset(want.map, 0, size_t(want.size));
    known.push_back({2u | 2u << 3 | 2u << 6, 0xFFFu << 12, 1u << 20 | 1u << 22 | 2u << 26, 0u});
  } else if (auto* const w = static_cast<volatile uint32_t*>(want.map); w[0]) {
    w[0] = 0;
    bool left = false, grown = false;
    for (uint32_t k = 0; k < kLeanSamplersWanted; ++k) {
      volatile uint32_t* const e = w + 4 + 4 * k;
      std::array<uint32_t, 4> s = {e[0], e[1], e[2], e[3]};
      if (!s[0]) continue;
      if (s != seen[k]) { seen[k] = s, left = true; continue; }  // counts once it is the same at two looks: the GPU may be writing it
      seen[k] = {};
      for (uint32_t j = 4; j-- > 0;) e[j] = 0;
      s[0] &= 0x7FFFFFFFu;
      if (std::find(known.begin(), known.end(), s) != known.end()) continue;
      if (known.size() >= kLeanOpenSamplers) {
        static bool told = false;
        if (!told) told = true, log::warn("d3d12x: lean: more than {} samplers found at run time", kLeanOpenSamplers - 1);
        continue;
      }
      known.push_back(s), grown = true;
      log::info("d3d12x: lean: sampler {} found at run time: {:08x} {:08x} {:08x} {:08x}{}", known.size() - 1, s[0], s[1], s[2], s[3], s[0] & 0x8000 ? " (texel coordinates: not handled)" : "");
    }
    if (left) w[0] = 1;
    if (grown) {
      uint32_t salt = table[0] ? table[0] : 0x9E3779B1u;
      for (int attempt = 0; attempt < 100000; ++attempt, salt = (salt * 0x2545F491u + 0x9E3779B9u) | 1u) {
        table.fill(0), table[0] = salt;
        bool ok = true;
        for (size_t k = 1; k < known.size() && ok; ++k) {
          const uint32_t key = lean_sampler_key(known[k].data()), at = (key * salt) >> 25;
          ok = !table[4 + at];
          table[4 + at] = uint32_t(k + 1) | key << 8;
        }
        if (ok) break;
      }
    }
  }
  to = table;
  static std::vector<VkSampler> made;  // (2026-12-26, speed) of `known`, which only grows, in its order
  if (!samplers_kept()) made.clear();
  while (made.size() < known.size()) made.push_back(lean_sampler(known[made.size()], false));
  samplers = made;
  return {want.buffer, 0, want.size};
}
const vc::Image* LeanEmpties::image(uint32_t kind, VkFormat format, uint32_t texel_bytes, bool sink, std::vector<VkImage>* undefined) {
  auto [it, fresh] = made_.try_emplace({kind, int(format), sink});
  if (fresh) {
    std::string err;
    it->second = vc::make_image(format, 1, 1, 1, kind, texel_bytes, &err);
    if (!it->second.image) log::warn("d3d12x: lean: empty image: {}", err);
    else if (undefined) undefined->push_back(it->second.image);
    else vc::upload(it->second, std::vector<uint8_t>(size_t(it->second.bytes()), 0), &err);
  }
  return it->second.image ? &it->second : nullptr;
}
const vc::Buffer& LeanEmpties::buffer(bool sink) {
  vc::Buffer& b = buffers_[sink];
  if (!b.buffer) {
    b = vc::make_buffer(lg::kLeanUniformBytes);
    if (b.map) std::memset(b.map, 0, size_t(b.size));
  }
  return b;
}
void lean_row_views(std::span<const vc::ArrayElement> elements, const uint32_t* rows, uint32_t count, std::vector<VkImageView>& sampled, std::vector<VkImageView>& storage) {
  sampled.assign(count, VK_NULL_HANDLE), storage.assign(count, VK_NULL_HANDLE);
  for (const auto& e : elements) {  // (fill_missing_image_elements adds stand-ins at the others)
    const uint32_t i = e.index / 2;
    if (i >= count) continue;
    const uint32_t flags = rows[size_t(i) * 4 + 2], kind = (flags >> 1) & 7, integers = flags & 1;
    if (e.index & 1) {
      if (e.binding == (integers ? 54 + kind : kind == 1 ? 53u : kind == 2 ? 51u : 50u)) sampled[i] = e.view;
    } else if (e.binding == (kind == 1 ? 43u : kind == 2 ? 46u : 40u) + integers) storage[i] = e.view;
  }
}
// The constants a program keeps behind its code (DescriptorPlan::tail), as it sees them: from kCodeBase on, zeros where the code itself is.
static const vc::Buffer* lean_code(const lg::DescriptorPlan& plan) {
  static std::mutex lock;
  const std::lock_guard hold(lock);
  if (!plan.host_tail && !plan.tail.empty() && plan.tail_at >= lg::kCodeBase) {
    const size_t from = plan.tail_at - lg::kCodeBase;
    auto b = std::make_shared<vc::Buffer>(vc::make_buffer(from + plan.tail.size() * 4));
    if (!b->map) return nullptr;
    std::memset(b->map, 0, from), std::memcpy(static_cast<uint8_t*>(b->map) + from, plan.tail.data(), plan.tail.size() * 4);
    plan.host_tail = b;
  }
  return static_cast<const vc::Buffer*>(plan.host_tail.get());
}
const char* lean_direct(const lg::LeanProgram& p, const LeanBound& in, std::vector<vc::Direct>& el) {
  using K = lg::LeanBinding;
  namespace gva = vkhost::gpuva;
  const lg::DescriptorPlan& plan = *in.plan;
  for (const K& b : p.bindings) {
    if (b.kind == K::open_memory) {
      if (!in.windows) return "memory windows";
      for (size_t k = 0; k <= in.windows->size(); ++k) {
        const bool last = k == in.windows->size();
        vc::Direct& e = el.emplace_back();
        e.binding = b.binding, e.type = vc::BindingType::storage_buffer, e.element = last ? lg::kLeanWindows - 1 : uint32_t(k);
        if (last) { const auto& z = in.empties->buffer(false); e.buffer = {z.buffer, 0, z.size}; continue; }
        const uint32_t g = (*in.windows)[k];
        const uint64_t at = uint64_t(g & 7) << 29;
        e.buffer = {gva::segment_buffer(g >> 3), at, std::min<uint64_t>((1ull << 30) - 4, (1ull << 32) - at)};
      }
      continue;
    }
    if (b.kind == K::open_floats || b.kind == K::open_uints) {
      if (!in.views) return "open images";
      for (const LeanOpenView& o : *in.views) {
        if (o.dim != (b.index & 7) || o.integers != (b.kind == K::open_uints)) continue;
        vc::Direct& e = el.emplace_back();
        e.binding = b.binding, e.type = vc::BindingType::sampled_image, e.element = o.element, e.image = {VK_NULL_HANDLE, o.view, VK_IMAGE_LAYOUT_GENERAL};
      }
      continue;
    }
    if (b.kind == K::open_samplers) {
      if (!in.samplers || in.samplers->empty()) return "open samplers";
      for (size_t k = 0; k < in.samplers->size(); ++k) {
        vc::Direct& e = el.emplace_back();
        e.binding = b.binding, e.type = vc::BindingType::sampler, e.element = uint32_t(k), e.image = {(*in.samplers)[k], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
      }
      continue;
    }
    const auto table = [&](const vc::Buffer* t, vc::Direct& e) { e.type = vc::BindingType::uniform_buffer; if (t) e.buffer = {t->buffer, t->offset, t->size}; return t != nullptr; };
    vc::Direct& e = el.emplace_back();
    e.binding = b.binding;
    switch (b.kind) {
      case K::uniform_buffer: case K::storage_buffer: {
        const bool uniform = b.kind == K::uniform_buffer, stored = plan.buffers[b.index].stored;
        const LeanRange& r = (*in.ranges)[b.index];
        e.type = uniform ? vc::BindingType::uniform_buffer : vc::BindingType::storage_buffer;
        const uint64_t low = r.base & 0xFFFFFFFFull, at = low & ~63ull, rest = low & 63;
        uint64_t n = (rest + r.bytes + 3) & ~3ull;
        if (uniform) n = std::min<uint64_t>(n, lg::kLeanUniformBytes);
        if (r.bytes && (r.base >> 32) == kLeanHostSegment && in.host.buffer) {
          if (at < in.host.range) { e.buffer = {in.host.buffer, in.host.offset + at, std::min<uint64_t>(n, in.host.range - at)}; break; }
        } else if (r.bytes && (r.base >> 32) == lg::kLeanCodeSegment) {
          const vc::Buffer* own = lean_code(plan);
          if (!own) return "constants behind the code";
          const uint64_t end = plan.tail_at - lg::kCodeBase + plan.tail.size() * 4ull;
          if (low >= lg::kCodeBase && at - lg::kCodeBase < end) { e.buffer = {own->buffer, own->offset + (at - lg::kCodeBase), std::min<uint64_t>(n, end - (at - lg::kCodeBase))}; break; }
        } else if (const VkBuffer seg = r.bytes ? shown_segment(r.base) : VK_NULL_HANDLE) {
          if (!in.imported) lean_import(r.base, r.bytes, stored);
          e.buffer = {seg, at, std::min<uint64_t>(n, (1ull << 32) - at)};
          break;
        } else if (r.bytes) lean_outside(r.base);
        const auto& z = in.empties->buffer(stored);
        e.buffer = {z.buffer, 0, z.size};
        break;
      }
      case K::sampled_image: case K::storage_image: {
        const bool sampled = b.kind == K::sampled_image;
        const auto& im = plan.images[b.index];
        e.type = sampled ? vc::BindingType::sampled_image : vc::BindingType::storage_image;
        const int32_t row = (*in.row_of)[b.index];
        VkImageView view = row >= 0 && !(*in.no_image)[b.index] ? (sampled ? in.rows.sampled : in.rows.storage)[size_t(row)] : VK_NULL_HANDLE;
        if (!view) {
          const auto [format, bytes] = lean_empty_format(im, in.facts->images[b.index], sampled);
          const vc::Image* z = in.empties->image(lean_image_kind(im.dim), format, bytes, !sampled, in.undefined);
          if (!z) return "empty image";
          view = z->view;
        }
        e.image = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
        break;
      }
      case K::open_table: if (!table(in.open_table, e)) return "open image table"; break;
      case K::open_memory_table: if (!table(in.memory_table, e)) return "memory table"; break;
      case K::sampler_table: if (!table(in.sampler_table, e)) return "open sampler table"; break;
      case K::open_want:
        if (!in.open || !in.open->want.buffer) return "open image list";
        e.type = vc::BindingType::storage_buffer, e.buffer = {in.open->want.buffer, 0, in.open->want.size};
        break;
      case K::open_memory_want:
        if (!in.open || !in.open->want_memory.buffer) return "memory list";
        e.type = vc::BindingType::storage_buffer, e.buffer = {in.open->want_memory.buffer, 0, in.open->want_memory.size};
        break;
      case K::mesh_output:
        if (!in.mesh_output.buffer) return "mesh output";
        e.type = vc::BindingType::storage_buffer, e.buffer = in.mesh_output;
        break;
      case K::pixel_locks: {
        static const vc::Buffer locks = [] { vc::Buffer b = vc::make_buffer(lg::kLeanLocks * 4); if (b.map) std::memset(b.map, 0, size_t(b.size)); return b; }();
        if (!locks.buffer) return "pixel locks";
        e.type = vc::BindingType::storage_buffer, e.buffer = {locks.buffer, 0, locks.size};
        break;
      }
      case K::sampler_want:
        if (!in.sampler_want.buffer) return "open sampler list";
        e.type = vc::BindingType::storage_buffer, e.buffer = in.sampler_want;
        break;
      default:
        e.type = vc::BindingType::sampler;
        e.image = {lean_sampler(in.val->samplers[b.index], b.kind == K::compare_sampler, in.cubes && b.index < in.cubes->size() && (*in.cubes)[b.index]), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
        break;
    }
  }
  return nullptr;
}
std::vector<vc::Binding> lean_bindings(const lg::LeanProgram& p) {
  using K = lg::LeanBinding;
  std::vector<vc::Binding> b;
  if (p.push_binding != ~0u) b.push_back({p.push_binding, vc::BindingType::uniform_buffer});
  for (const auto& x : p.bindings) {
    if (x.kind == K::open_samplers) { b.push_back({x.binding, vc::BindingType::sampler, lg::kLeanOpenSamplers}); continue; }
    const bool open = x.kind == K::open_floats || x.kind == K::open_uints;
    const vc::BindingType type = x.kind == K::uniform_buffer || x.kind == K::open_table || x.kind == K::open_memory_table || x.kind == K::sampler_table ? vc::BindingType::uniform_buffer
                                 : x.kind == K::storage_buffer || x.kind == K::mesh_output || x.kind == K::open_want || x.kind == K::open_memory || x.kind == K::open_memory_want || x.kind == K::sampler_want || x.kind == K::pixel_locks
                                     ? vc::BindingType::storage_buffer
                                 : x.kind == K::sampled_image || open ? vc::BindingType::sampled_image
                                 : x.kind == K::storage_image         ? vc::BindingType::storage_image
                                                                      : vc::BindingType::sampler;
    b.push_back({x.binding, type, open ? lg::lean_open_count(x.index, x.kind == K::open_uints) : x.kind == K::open_memory ? lg::kLeanWindows : 1u});
  }
  return b;
}

}  // namespace gdk::hle::d3d12x
