// `gdkcompat study-accc <file>`: decodes the ACCC header by correlation. For every program in
// the file the code itself gives facts (registers used, registers read before written = state
// the hardware preloads, wave size from lane-mask operations, LDS use). Every bit field of the
// 292-byte prefix is tested against hypotheses about those facts; fields that agree in every
// program are reported. Statistics and field positions only: no shader bytes are printed.

#include "app/study_accc.h"

#include "lifter/console_lifter.h"
#include "lifter/gfx10_regs.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <vector>

namespace gdk::app {
namespace {

using namespace gdk::lifter;

struct Sample {
  std::vector<uint8_t> prefix;  // 292 bytes
  gfx10::RegisterUse use;
  uint32_t psv_size = 0;        // PSV0 runtime-info size (24 v0, 36 v1, 48 v2+)
  uint32_t threads[3] = {0, 0, 0};  // PSVRuntimeInfo2::NumThreadsX/Y/Z when present
};

uint32_t field(const Sample& s, uint32_t dword, uint32_t lo, uint32_t width) {
  uint32_t v;
  std::memcpy(&v, s.prefix.data() + dword * 4, 4);
  return width == 32 ? v : (v >> lo) & ((1u << width) - 1);
}

}  // namespace

int study_accc(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), {});
  std::vector<Sample> samples;
  for (size_t i = 0; i + 32 <= data.size(); ++i) {
    if (std::memcmp(data.data() + i, "DXBC", 4) != 0) continue;
    uint32_t total;
    std::memcpy(&total, data.data() + i + 24, 4);
    if (total > data.size() - i || total < 32) continue;
    auto info = inspect_container({data.data() + i, total});
    if (info.kind == ConsoleProgramInfo::Kind::accc && info.program.ok()) {
      // The part's bytes: find the ACCC part again for its prefix.
      uint32_t count;
      std::memcpy(&count, data.data() + i + 28, 4);
      Sample s;
      bool have = false;
      for (uint32_t k = 0; k < count && k < 64; ++k) {
        uint32_t off;
        std::memcpy(&off, data.data() + i + 32 + k * 4, 4);
        const uint8_t* part = data.data() + i + off;
        if (std::memcmp(part, "ACCC", 4) == 0) {
          s.prefix.assign(part + 8, part + 8 + 292);
          s.use = gfx10::scan_registers(info.program);
          have = true;
        } else if (std::memcmp(part, "PSV0", 4) == 0) {
          // DxilPipelineStateValidation: uint32 runtime-info size, then PSVRuntimeInfo0/1/2.
          std::memcpy(&s.psv_size, part + 8, 4);
          if (s.psv_size >= 48) std::memcpy(s.threads, part + 8 + 4 + 36, 12);
        }
      }
      if (have) samples.push_back(std::move(s));
    }
    i += total - 1;
  }
  const size_t n = samples.size();
  std::cout << std::format("{}: {} programs\n", path.filename().string(), n);
  if (n == 0) return 0;

  // ---- What the code says ----
  std::map<int, int> vgprs, sgpr_pre, vgpr_pre, waves;
  int lds = 0;
  for (const auto& s : samples) {
    ++vgprs[s.use.max_vgpr + 1];
    ++sgpr_pre[s.use.max_sgpr_read_before_write + 1];
    ++vgpr_pre[s.use.max_vgpr_read_before_write + 1];
    ++waves[s.use.exec_ops_b64 > s.use.exec_ops_b32 ? 64 : s.use.exec_ops_b32 > 0 ? 32 : 0];
    lds += s.use.uses_lds;
  }
  auto hist = [](const std::map<int, int>& m) {
    std::string r;
    for (auto& [k, v] : m) r += std::format(" {}:{}", k, v);
    return r;
  };
  std::cout << "  from the code:\n";
  std::cout << "    VGPRs used (count: programs):" << hist(vgprs) << '\n';
  std::cout << "    SGPRs preloaded (read before written):" << hist(sgpr_pre) << '\n';
  std::cout << "    VGPRs preloaded (thread ids):" << hist(vgpr_pre) << '\n';
  std::cout << "    wave size from lane-mask ops (0: none seen):" << hist(waves) << '\n';
  std::cout << std::format("    programs using LDS: {}\n", lds);

  // ---- Field search ----
  struct Hit {
    std::string what;
    uint32_t dword, lo, width;
    bool varies;
  };
  std::vector<Hit> hits;
  auto search = [&](const std::string& what, uint32_t min_w, uint32_t max_w,
                    const std::function<bool(const Sample&, uint32_t)>& holds) {
    for (uint32_t d = 0; d < 73; ++d)
      for (uint32_t w = min_w; w <= max_w; ++w)
        for (uint32_t lo = 0; lo + w <= 32; ++lo) {
          bool all = true;
          std::set<uint32_t> values;
          for (const auto& s : samples) {
            const uint32_t f = field(s, d, lo, w);
            values.insert(f);
            if (!holds(s, f)) {
              all = false;
              break;
            }
          }
          if (all) hits.push_back({what, d, lo, w, values.size() > 1});
        }
  };
  for (uint32_t g : {4u, 8u}) {
    search(std::format("VGPR allocation in granules of {} ((f+1)*{} covers the use, tightly)", g, g), 4, 8,
           [g](const Sample& s, uint32_t f) {
             const uint32_t used = s.use.max_vgpr + 1, alloc = (f + 1) * g;
             return alloc >= used && alloc < used + g;
           });
  }
  search("preloaded SGPR count (exact)", 4, 6,
         [](const Sample& s, uint32_t f) { return f == uint32_t(s.use.max_sgpr_read_before_write + 1); });
  search("user SGPR count (0..3 below the preloaded count)", 5, 5, [](const Sample& s, uint32_t f) {
    const int pre = s.use.max_sgpr_read_before_write + 1;
    return int(f) <= pre && pre <= int(f) + 3;
  });
  search("thread-id VGPR components - 1", 2, 2,
         [](const Sample& s, uint32_t f) { return f == uint32_t(std::max(0, s.use.max_vgpr_read_before_write)); });
  if (waves.size() > 1)
    search("wave64 flag", 1, 1, [](const Sample& s, uint32_t f) {
      return f == uint32_t(s.use.exec_ops_b64 > s.use.exec_ops_b32);
    });
  if (lds > 0 && lds < int(n))
    search("LDS size (non-zero exactly when the code uses LDS)", 6, 16,
           [](const Sample& s, uint32_t f) { return (f != 0) == s.use.uses_lds; });

  // Report: fields that vary across programs are the informative ones.
  std::map<std::string, std::vector<std::string>> by_what;
  for (const auto& h : hits)
    if (h.varies) by_what[h.what].push_back(std::format("dword {} (+{}) bits {}..{}", h.dword, h.dword * 4, h.lo, h.lo + h.width - 1));
  std::cout << "  header fields consistent in every program (and varying between them):\n";
  for (auto& [what, list] : by_what) {
    std::cout << std::format("    {}: {} candidate(s)", what, list.size());
    for (size_t k = 0; k < std::min<size_t>(list.size(), 6); ++k) std::cout << (k ? "; " : ": ") << list[k];
    std::cout << '\n';
  }

  // Thread-group size: three consecutive dwords in 1..1024 whose product is a legal group size.
  std::cout << "  thread-group size candidates (low 16 bits of 3 consecutive dwords, as COMPUTE_NUM_THREAD_X/Y/Z):";
  bool any = false;
  for (uint32_t d = 0; d + 3 <= 73; ++d) {
    bool all = true;
    std::set<uint32_t> products;
    for (const auto& s : samples) {
      const uint32_t x = field(s, d, 0, 16), y = field(s, d + 1, 0, 16), z = field(s, d + 2, 0, 16);
      const uint64_t p = uint64_t(x) * y * z;
      if (!x || !y || !z || x > 1024 || y > 1024 || z > 64 || p < 32 || p > 1024 || (p & (p - 1)) || x < y) {
        all = false;
        break;
      }
      products.insert(uint32_t(p));
    }
    if (all) {
      any = true;
      std::map<std::string, int> shapes;
      for (const auto& s : samples)
        ++shapes[std::format("{}x{}x{}", field(s, d, 0, 16), field(s, d + 1, 0, 16), field(s, d + 2, 0, 16))];
      std::string ps;
      for (auto& [shape, c] : shapes) ps += std::format(" {}:{}", shape, c);
      std::cout << std::format(" [dword {} (+{}); shapes{}]", d, d * 4, ps);
    }
  }
  std::cout << (any ? "\n" : " none\n");
  {
    std::map<std::string, int> shapes;
    for (const auto& s : samples)
      ++shapes[std::format("psv runtime info {} bytes: {}x{}x{} with wave{} code", s.psv_size, s.threads[0],
                           s.threads[1], s.threads[2], s.use.exec_ops_b64 > s.use.exec_ops_b32 ? 64 : 32)];
    std::cout << "  PSV0 thread-group sizes:\n";
    for (auto& [k, c] : shapes) std::cout << std::format("    {} (x{})\n", k, c);
  }

  // Hypothesis check: dwords 25/26 as COMPUTE_PGM_RSRC1/RSRC2 (AMD's public register layout:
  // RSRC1 VGPRS[5:0] SGPRS[9:6] ...; RSRC2 SCRATCH_EN[0] USER_SGPR[5:1] TGID_X/Y/Z_EN[7..9]
  // TG_SIZE_EN[10] TIDIG_COMP_CNT[12:11] LDS_SIZE[23:15]). One line per distinct combination.
  for (uint32_t base : {24u, 25u, 26u}) {
    std::cout << std::format("  as RSRC1 = dword {}, RSRC2 = dword {}:\n", base, base + 1);
    std::map<std::string, int> rows;
    for (const auto& s : samples) {
      const uint32_t r1 = field(s, base, 0, 32), r2 = field(s, base + 1, 0, 32);
      const uint32_t vg = r1 & 0x3F, user = (r2 >> 1) & 0x1F, tg = (r2 >> 7) & 0x7, tidig = (r2 >> 11) & 3,
                     ldsz = (r2 >> 15) & 0x1FF;
      const int pre_s = s.use.max_sgpr_read_before_write + 1, pre_v = s.use.max_vgpr_read_before_write + 1;
      const int tg_count = (tg & 1) + (tg >> 1 & 1) + (tg >> 2 & 1);
      rows[std::format("vgpr field {:2} (x4={:3} x8={:3}) vs used {:3} | user_sgpr {:2} + tgid {} = {:2} vs preloaded {:2} | "
                       "tidig {} vs vgprs preloaded {} | lds {:3} vs uses lds {}",
                       vg, (vg + 1) * 4, (vg + 1) * 8, s.use.max_vgpr + 1, user, tg_count, user + tg_count, pre_s,
                       tidig, pre_v, ldsz, s.use.uses_lds ? "yes" : "no")]++;
    }
    for (auto& [r, c] : rows) std::cout << std::format("    {}  (x{})\n", r, c);
  }
  return 0;
}

}  // namespace gdk::app
