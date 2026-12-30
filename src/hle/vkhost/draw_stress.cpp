// (2026-12-22) `gdkcompat vk-draw-stress <request> [seconds] [seed] [style]`: one compiled draw program of the pipeline store, drawn outside the
// game over random but valid inputs (every descriptor written, every table row in range), to find programs that lose the GPU and what it takes.
// The mesh programs' vertex stage (binding 93) gets random triangles. Exit 0: survived, 7: device lost, others: not runnable here.
// (2026-12-23) Storage images too. GDK_STRESS_LEAVE=<binding>: the elements of that array no row has of its own stay unwritten;
// GDK_STRESS_DEAD=<index>: the storage index of the rows past the storage arrays (exec276's loss: 84 and 0). GDK_STRESS_STALE=1: the first
// draw's set has that element, an image destroyed afterwards; its pool is used again, as in a run.
// (2026-12-23, exec277: the scene's programs lose the GPU only in long batches) <request> may name several, separated by ';'.
// GDK_STRESS_BATCH=<n>: n draws per batch, of any of them; GDK_STRESS_COST0=1: their cost stays unknown, so every heavy one is cut into 4 x 4
// submissions; GDK_STRESS_ASYNC=1: two batches in flight; GDK_STRESS_WILD=1|2: storage | sampled indices of some rows are random numbers.
#include "hle/vkhost/compute.h"
#include "hle/vkhost/fault.h"
#include "hle/vkhost/gpuva.h"
#include "hle/vkhost/vkhost.h"
#include "hle/xmem/xmem.h"
#include "lifter/gfx10_exec.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <random>
#include <set>

namespace gdk::hle::vkhost::compute {
namespace lg = lifter::gfx10;

namespace {
struct StressTargets {
  std::string shape;
  Image color, depth;
  std::vector<Image> extra;
};
struct StressProgram {
  GraphicsRequest rq;
  std::unique_ptr<Pipeline> pipe;
  std::vector<ArrayElement> elements;
  std::vector<std::vector<Buffer>> sets;  // its single buffers, some times over
  StressTargets* targets = nullptr;
};
uint32_t stress_number(const char* name, uint32_t otherwise) {
  const char* v = std::getenv(name);
  return v && *v ? uint32_t(std::strtoul(v, nullptr, 0)) : otherwise;
}
}  // namespace

int draw_stress_main(const wchar_t* request, double seconds, uint32_t seed, int only_style) {
  std::vector<StressProgram> programs;
  for (std::wstring_view rest = request; !rest.empty();) {
    const size_t n = rest.find(L';');
    const std::wstring file(rest.substr(0, n));
    rest = n == rest.npos ? std::wstring_view{} : rest.substr(n + 1);
    if (!file.empty() && !read_graphics_request(file, programs.emplace_back().rq)) return std::fprintf(stderr, "not a graphics request\n"), 2;
  }
  if (programs.empty()) return std::fprintf(stderr, "no request\n"), 2;
  if (!init()) return 3;
  std::string err;
  for (StressProgram& p : programs)
    if (!(p.pipe = create_graphics(p.rq, &err))) return std::fprintf(stderr, "pipeline: %s\n", err.c_str()), 4;
  std::mt19937 rng(seed);
  auto rnd = [&](uint32_t n) { return uint32_t(rng() % n); };

  // title memory: 256 MiB of one segment, the 1 GiB window over it in every window slot
  gpuva::set_lazy(true);
  constexpr size_t kBytes = 256u << 20;
  auto* mem = static_cast<uint32_t*>(xmem::gpu_alloc(kBytes, false));
  const uint64_t va = reinterpret_cast<uint64_t>(mem);
  if (!mem || !gpuva::ensure(mem, kBytes)) return std::fprintf(stderr, "no title memory\n"), 5;
  Buffer window = view_buffer(gpuva::segment_buffer(uint32_t(va >> 32)), (va & 0xFFFFFFFFull) & ~0x3FFFFFFFull, (VkDeviceSize(1) << 30) - 4);

  // images: 64 rows, 2D and 2D-array views of several formats
  constexpr uint32_t kRows = 64;
  const std::pair<VkFormat, uint32_t> formats[] = {{VK_FORMAT_R8G8B8A8_UNORM, 4}, {VK_FORMAT_R8_UNORM, 1}, {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8}, {VK_FORMAT_BC5_UNORM_BLOCK, 16},
                                                   {VK_FORMAT_BC7_SRGB_BLOCK, 16}, {VK_FORMAT_R16G16B16A16_SFLOAT, 8}, {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4}};
  std::vector<Image> images;
  std::vector<ArrayElement> elements;
  std::vector<uint32_t> table(size_t(kRows) * 4 + lg::kTexHashSlots, 0);
  uint32_t have51 = 0, have52 = 0;
  for (const StressProgram& p : programs)
    for (const Binding& b : p.rq.bindings) {
      if (b.binding == 51) have51 = std::max(have51, b.count);
      else if (b.binding == 52) have52 = std::max(have52, b.count);
      else if (b.type != BindingType::storage_buffer && b.type != BindingType::uniform_buffer && !(b.binding >= 40 && b.binding <= 84))
        return std::fprintf(stderr, "binding %u is not covered\n", b.binding), 6;
    }
  const uint32_t leave = stress_number("GDK_STRESS_LEAVE", ~0u), dead = stress_number("GDK_STRESS_DEAD", 2 * lg::kMaxImages - 1), wild = stress_number("GDK_STRESS_WILD", 0);
  for (uint32_t r = 0; r < kRows; ++r) {
    if (r % 8 == 5) {  // an integer surface of the targets' size (R32G32_UINT: 64-bit maxima)
      images.push_back(make_image(VK_FORMAT_R32G32_UINT, 1280, 720, 1, 0, 8, &err));
      if (!images.back().image) return std::fprintf(stderr, "image: %s\n", err.c_str()), 5;
      if (!upload(images.back(), std::vector<uint8_t>(images.back().bytes(), 0), &err)) return std::fprintf(stderr, "upload: %s\n", err.c_str()), 5;
      table[r * 4] = 0x05000000u + r * 0x1000u, table[r * 4 + 1] = r < lg::kMaxImages ? 2 * r : dead, table[r * 4 + 2] = 1, table[r * 4 + 3] = 2 * r + 1;
      elements.push_back({54u, 2 * r + 1, images.back().view});
      if (r < lg::kMaxImages) elements.push_back({41u, 2 * r, images.back().view}), elements.push_back({84u, 2 * r, images.back().view});
      continue;
    }
    const bool array = have51 && r % 4 == 3;
    const auto [f, texel] = formats[rnd(7)];
    const uint32_t w = 4u << rnd(8), h = 4u << rnd(8), layers = array ? 1 + rnd(6) : 1;
    images.push_back(make_image(f, w, h, layers, array ? 2u : 0u, texel, &err));
    if (!images.back().image) return std::fprintf(stderr, "image: %s\n", err.c_str()), 5;
    std::vector<uint8_t> px(images.back().bytes());
    for (auto& x : px) x = uint8_t(rng());
    if (!upload(images.back(), px, &err)) return std::fprintf(stderr, "upload: %s\n", err.c_str()), 5;
    table[r * 4] = 0x05000000u + r * 0x1000u, table[r * 4 + 1] = r < lg::kMaxImages ? 2 * r : dead, table[r * 4 + 2] = array ? 2u << 1 : 0u, table[r * 4 + 3] = 2 * r + 1;
    elements.push_back({array ? 51u : 50u, 2 * r + 1, images.back().view});
    if (r % 4 == 2 && (wild & 1)) table[r * 4 + 1] = uint32_t(rng());
    if (r % 4 == 2 && (wild & 2)) table[r * 4 + 3] = uint32_t(rng());
  }
  lg::tex_hash_build(table.data(), kRows, table.data() + size_t(kRows) * 4);
  std::map<std::pair<int, uint32_t>, VkImageView> fillers;
  for (StressProgram& p : programs) {  // its elements, and a stand-in in every other one of the image arrays
    std::set<std::pair<uint32_t, uint32_t>> have;
    std::map<uint32_t, uint32_t> known;
    for (const Binding& b : p.rq.bindings) known[b.binding] = b.count;
    p.elements = elements;
    std::erase_if(p.elements, [&](const ArrayElement& e) { return !known.contains(e.binding) || e.index >= known[e.binding]; });
    for (const auto& e : p.elements) have.insert({e.binding, e.index});
    for (const Binding& b : p.rq.bindings) {
      if (b.binding < 40 || b.binding > 84 || b.binding == 52 || b.binding == leave) continue;
      static constexpr std::pair<VkFormat, uint32_t> kTyped[8] = {{VK_FORMAT_R8G8B8A8_UNORM, 4}, {VK_FORMAT_R8G8B8A8_UNORM, 4}, {VK_FORMAT_R32_SFLOAT, 4}, {VK_FORMAT_R16G16_SFLOAT, 4},
                                                                  {VK_FORMAT_R16G16B16A16_SFLOAT, 8}, {VK_FORMAT_R32G32B32A32_SFLOAT, 16}, {VK_FORMAT_R32_UINT, 4}, {VK_FORMAT_R32G32B32A32_UINT, 16}};
      std::pair<VkFormat, uint32_t> f = kTyped[0];
      uint32_t kind = 0;
      if (b.binding <= 48) kind = (b.binding - 40) / 3, f = kTyped[(b.binding - 40) % 3 ? 6 : 0];
      else if (b.binding == 84) f = {VK_FORMAT_R32G32_UINT, 8};
      else if (b.binding >= 60) kind = (b.binding - 60) / 8, f = kTyped[(b.binding - 60) & 7];
      else if (b.binding >= 54) kind = b.binding - 54, f = kTyped[6];
      else kind = b.binding == 53 ? 1 : b.binding == 51 ? 2 : 0;
      VkImageView& v = fillers[{int(f.first), kind}];
      if (!v) {
        images.push_back(make_image(f.first, 4, 4, kind ? 4 : 1, kind, f.second, &err));
        if (!images.back().image || !upload(images.back(), std::vector<uint8_t>(images.back().bytes(), 0), &err)) return std::fprintf(stderr, "stand-in: %s\n", err.c_str()), 5;
        v = images.back().view;
      }
      for (uint32_t i = 0; i < b.count; ++i) if (!have.contains({b.binding, i})) p.elements.push_back({b.binding, i, v});
    }
  }
  std::vector<Sampler> samplers;
  for (uint32_t i = 0; i < have52; ++i) {
    const lg::HostSampler hs = lg::sampler_palette_entry(i);
    static constexpr VkSamplerAddressMode kModes[5] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                                       VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = hs.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST, si.minFilter = hs.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.addressModeU = kModes[hs.address_u], si.addressModeV = kModes[hs.address_v], si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = VK_LOD_CLAMP_NONE;
    samplers.push_back(make_sampler(si));
  }
  for (StressProgram& p : programs) {
    for (const Binding& b : p.rq.bindings)
      if (b.binding == 52) for (uint32_t i = 0; i < b.count; ++i) p.elements.push_back({52, i, VK_NULL_HANDLE, samplers[i].sampler});
    for (uint32_t k = 0; k < lg::kMaxWindows; ++k) {
      ArrayElement e{90, k};
      e.buffer = &window;
      p.elements.push_back(e);
    }
  }

  // targets
  constexpr uint32_t W = 1280, H = 720;
  auto texel_of = [](VkFormat f) -> uint32_t {
    switch (f) {
      case VK_FORMAT_R8_UNORM: return 1;
      case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: return 2;
      case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: return 8;
      case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
      default: return 4;
    }
  };
  std::deque<StressTargets> targets;  // one of each kind
  for (StressProgram& p : programs) {
    const GraphicsRequest& rq = p.rq;
    const bool with_depth = rq.has_depth && rq.depth.format != VK_FORMAT_UNDEFINED;
    std::string shape = std::format("color {}", int(rq.color));
    for (const VkFormat f : rq.extra) shape += std::format(" + {}", int(f));
    shape += std::format(", depth {}", with_depth ? int(rq.depth.format) : 0);
    std::printf("%s, %zu bindings, pixel program %zu KiB\n", shape.c_str(), rq.bindings.size(), rq.ps.size() >> 8), std::fflush(stdout);
    if (p.pipe && !p.pipe->stats.empty()) std::printf("  the driver's figures: %s\n", p.pipe->stats.c_str()), std::fflush(stdout);  // GDK_VK_PIPELINE_STATS=1
    for (StressTargets& t : targets) if (t.shape == shape) p.targets = &t;
    if (p.targets) continue;
    StressTargets& t = targets.emplace_back();
    p.targets = &t, t.shape = shape, t.extra.resize(rq.extra.size());
    t.color = rq.color == VK_FORMAT_R8G8B8A8_SRGB ? make_color_target_srgb(W, H, &err, true) : make_color_target(rq.color, W, H, texel_of(rq.color), &err);
    if (!t.color.image) return std::fprintf(stderr, "target: %s\n", err.c_str()), 5;
    for (size_t k = 0; k < rq.extra.size(); ++k) {
      if (rq.extra[k] == VK_FORMAT_UNDEFINED) continue;
      t.extra[k] = make_color_target(rq.extra[k], W, H, texel_of(rq.extra[k]), &err);
      if (!t.extra[k].image) return std::fprintf(stderr, "target %zu: %s\n", k + 1, err.c_str()), 5;
    }
    if (with_depth) t.depth = make_depth_image(W, H, &err);
  }

  static const char* const kStyles[] = {"zeros", "small integers", "floats", "random words", "descriptors"};
  Image stale;
  if (std::getenv("GDK_STRESS_STALE") && leave != ~0u) stale = make_image(VK_FORMAT_R32G32_UINT, 1280, 720, 1, 0, 8, &err);
  const auto t0 = std::chrono::steady_clock::now();
  auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
  const uint32_t per_batch = std::max(1u, stress_number("GDK_STRESS_BATCH", 1)), kept_sets = per_batch > 1 ? 4 : 1;
  const bool unknown_cost = stress_number("GDK_STRESS_COST0", 0), async = stress_number("GDK_STRESS_ASYNC", 0);
  std::deque<std::unique_ptr<Batch>> flying;
  uint64_t draws = 0, pieces = 0;
  double worst = 0;
  for (uint32_t round = 0; elapsed() < seconds; ++round) {
    const int style = only_style >= 0 ? std::min(only_style, 4) : int(round % 5);
    auto word = [&]() -> uint32_t {
      if (rnd(4) == 0) return table[size_t(rnd(kRows)) * 4];  // a texture key
      float f = 0;
      switch (style) {
        case 0: return 0;
        case 1: return rnd(1024);
        case 2: f = (float(rng()) / 4294967296.0f - 0.5f) * float(1u << rnd(12)); break;
        case 4:
          if (rnd(3) == 0) return rnd(1u << 21) * 64;  // an aligned address in the memory window
          if (rnd(2) == 0) return rnd(4);
          f = float(rng()) / 4294967296.0f;
          break;
        default: return uint32_t(rng());
      }
      uint32_t u;
      std::memcpy(&u, &f, 4);
      return u;
    };
    if (per_batch > 1 ? round == 0 || rnd(8) == 0 : round < 5 || rnd(8) == 0) {
      std::vector<uint32_t> block(1u << 18);
      for (auto& x : block) x = word();
      if (style == 4)  // half the 32-byte records are image descriptors: a row's key, 1280 x 720, 32_32_UINT in every other one
        for (size_t at = 0; at + 8 <= block.size(); at += 8) {
          if (rnd(2)) continue;
          const bool wide = rnd(2);
          const uint32_t r = wide ? rnd(kRows / 8) * 8 + 5 : rnd(kRows), w = 1280 - 1, h = 720 - 1;
          block[at] = table[size_t(r) * 4], block[at + 1] = (wide ? 62u : 56u) << 20 | (w & 3) << 30, block[at + 2] = w >> 2 | h << 14, block[at + 3] = 9u << 28 | 0xFACu;
          block[at + 4] = block[at + 5] = block[at + 6] = block[at + 7] = 0;
        }
      for (size_t at = 0; at < kBytes / 4; at += block.size()) std::memcpy(mem + at, block.data(), block.size() * 4);
    }
    constexpr uint32_t kGroups = 6;
    const auto fill_set = [&](const GraphicsRequest& rq, std::vector<Buffer>& own) -> bool {
    for (const Binding& b : rq.bindings) {
      if ((b.type != BindingType::storage_buffer && b.type != BindingType::uniform_buffer) || b.count > 1) continue;
      own.push_back(make_buffer(b.type == BindingType::uniform_buffer ? 65536 : 1u << 20));
      Buffer& o = own.back();
      if (!o.map) return false;
      auto* w = static_cast<uint32_t*>(o.map);
      const size_t n = o.size / 4;
      std::memset(o.map, 0, o.size);
      if (b.binding == 12) w[0] = 0xFFFFFFFCu, w[1] = kRows;                                         // HostData: table rows in use
      else if (b.binding == 20) std::memcpy(o.map, table.data(), table.size() * 4);                  // rows and hash index
      else if (b.binding == 91) for (size_t k = 0; k < 1024; ++k) w[k] = int32_t(rnd(lg::kMaxWindows));  // window slots
      else if (b.binding == 93) {  // the mesh program's output: every slot size works, the vertex stage limits the counts itself
        for (size_t k = 0; k < n; ++k) {
          const float f = k % 4 == 3 ? 1.0f : (float(rng()) / 2147483648.0f - 1.0f);
          std::memcpy(&w[k], &f, 4);
        }
        for (uint32_t a = 0; a <= 16; ++a) {
          const uint32_t slot = lg::mesh_slot_bytes(0, a) / 4, prims = (16 + lg::kMeshVerts * lg::mesh_vertex_bytes(0, a)) / 4;
          if (rq.vs.empty()) break;
          // the slot size this vertex program was made for is one of its constants
          bool mine = false;
          for (size_t i = 5; i + 3 < rq.vs.size() && (rq.vs[i] >> 16); i += rq.vs[i] >> 16) mine |= (rq.vs[i] & 0xFFFF) == 43 && rq.vs[i + 3] == slot * 4;
          if (!mine) continue;
          for (uint32_t g = 0; g < kGroups; ++g) {
            w[g * slot] = lg::kMeshVerts, w[g * slot + 1] = lg::kMeshPrims;
            // small triangles as a scene's: vertices in threes around a random point; now and then a stray vertex, not-a-number or a huge value
            const uint32_t vb = lg::mesh_vertex_bytes(0, a) / 4;
            float cx = 0, cy = 0;
            for (uint32_t v = 0; v < lg::kMeshVerts; ++v) {
              if (v % 3 == 0) cx = float(rnd(2000)) / 1000.0f - 1.0f, cy = float(rnd(2000)) / 1000.0f - 1.0f;
              const uint32_t odd = rnd(400);
              const float pos[4] = {odd == 0 ? 1e30f : cx + float(rnd(100)) / 1500.0f, odd == 1 ? std::nanf("") : cy + float(rnd(100)) / 1000.0f, float(rnd(1000)) / 1000.0f,
                                    odd == 2 ? -1.0f : odd == 3 ? 0.0f : 1.0f};
              std::memcpy(&w[g * slot + 4 + v * vb], pos, 16);
              for (uint32_t q = 4; q < vb; ++q) w[g * slot + 4 + v * vb + q] = rnd(3) ? w[g * slot + 4 + v * vb + q] : word();
            }
            for (uint32_t p = 0; p < lg::kMeshPrims; ++p) {
              const uint32_t v = rnd(42) * 3;
              w[g * slot + prims + p] = v | (v + 1) << 10 | (v + 2) << 20;
            }
          }
          break;
        }
      } else for (size_t k = 0; k < n; ++k) w[k] = word();
    }
    return true;
    };
    const auto lost = [&](double wall, const Batch* on = nullptr) {
      std::printf("LOST after %llu draws (%llu pieces), round %u, style \"%s\", %.0f ms into the batch: %s\n", static_cast<unsigned long long>(draws),
                  static_cast<unsigned long long>(pieces), round, kStyles[style], wall, err.c_str());
      if (on) std::printf("the batch:%s\n", on->progress().c_str());
      return 7;
    };
    for (size_t k = 0; k < programs.size(); ++k) {  // new contents: the first time for all, later for one program at a time, with nothing in flight
      StressProgram& p = programs[k];
      if (round && per_batch > 1 && k != round % programs.size()) continue;
      for (; !flying.empty(); flying.pop_front()) if (flying.front()->wait(&err) < 0) return lost(0, flying.front().get());
      p.sets.clear(), p.sets.resize(kept_sets);
      for (auto& own : p.sets) if (!fill_set(p.rq, own)) return std::fprintf(stderr, "buffer\n"), 5;
    }
    {
    auto batch = std::make_unique<Batch>();
    const float zero[4] = {0, 0, 0, 0}, far_depth = 0.5f;
    std::set<const StressTargets*> begun;
    for (uint32_t n = 0; n < per_batch; ++n) {
      StressProgram& p = programs[rnd(uint32_t(programs.size()))];
      StressTargets& t = *p.targets;
      const bool first = begun.insert(&t).second;
      std::vector<Buffer> bufs;
      for (const Buffer& o : p.sets[rnd(kept_sets)]) bufs.push_back(view_buffer(o.buffer, 0, o.size));
      std::vector<Batch::ExtraTarget> extra(t.extra.size());
      for (size_t k = 0; k < extra.size(); ++k) if (t.extra[k].image) extra[k] = {&t.extra[k], first};
      std::vector<ArrayElement> all = p.elements;
      if (stale.image) all.push_back({leave, dead, stale.view});
      if (unknown_cost) p.pipe->cost->store(0.0f);
      if (!batch->draw(*p.pipe, std::move(bufs), t.color, kGroups * lg::kMeshPrims * 3, {}, first ? zero : nullptr, all, &err, nullptr, extra, nullptr, 1,
                       t.depth.image ? &t.depth : nullptr, first && t.depth.image ? &far_depth : nullptr))
        return std::fprintf(stderr, "draw: %s\n", err.c_str()), 5;
      ++draws;
    }
    pieces += per_batch + batch->draw_slices();
    const auto s0 = elapsed();
    if (async) {
      if (!batch->submit_async(&err)) return lost((elapsed() - s0) * 1000, flying.empty() ? batch.get() : flying.front().get());
      flying.push_back(std::move(batch));
      if (flying.size() > 2) {
        if (flying.front()->wait(&err) < 0) return lost((elapsed() - s0) * 1000, flying.front().get());
        flying.pop_front();
      }
    } else if (batch->submit(&err) < 0) return lost((elapsed() - s0) * 1000, batch.get());
    worst = std::max(worst, (elapsed() - s0) * 1000);
    }
    if (stale.image) stale = Image{}, std::printf("the image behind element %u of binding %u is gone\n", dead, leave), std::fflush(stdout);
  }
  for (uint32_t r = 5; r < lg::kMaxImages; r += 8) {  // whether the programs came to their 64-bit maxima at all
    std::vector<uint8_t> px(images[r].bytes());
    size_t set = 0;
    if (download(images[r], px, &err)) for (size_t k = 0; k + 8 <= px.size(); k += 8) set += std::any_of(px.begin() + ptrdiff_t(k), px.begin() + ptrdiff_t(k + 8), [](uint8_t x) { return x != 0; });
    std::printf("integer surface of row %u: %zu texels written\n", r, set);
  }
  if (stress_number("GDK_STRESS_WINDOWS", 0)) std::printf("windows:%s\n", fault::windows().c_str());
  for (; !flying.empty(); flying.pop_front()) if (flying.front()->wait(&err) < 0) return std::printf("LOST in the last batches: %s\n", err.c_str()), 7;
  std::printf("survived %llu draws (%llu pieces) in %.0f s; longest %.0f ms\n", static_cast<unsigned long long>(draws), static_cast<unsigned long long>(pieces), elapsed(), worst);
  return 0;
}
}  // namespace gdk::hle::vkhost::compute
