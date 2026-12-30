// Statistical probes for planning Subsystem 3. Nothing here disassembles or
// prints guest code; the probes only count byte patterns and references.
//
//   gdkcompat analyze-gfx <image> [<image>...]
//     * IAT cross-references: how many call/jmp/mov [rip+disp32] sites (and how
//       many distinct functions, via .pdata) reference each graphics import.
//     * PM4 scan: frequency of 32-bit values shaped like AMD PM4 type-3 packet
//       headers (opcode table from Mesa's public sid.h) in executable sections,
//       normalized per MiB and compared with undefined-opcode noise. Titles that
//       emit GPU command buffers inline show large spikes on SET_SH_REG,
//       SET_CONTEXT_REG, DRAW_* / DISPATCH_*.
//
//   gdkcompat analyze-archive <file>
//     Header magic, sampled byte entropy, and DXBC/DXIL container signatures.
//     Encrypted or compressed archives are reported as such, never decoded.

#include "app/analyze.h"

#include "common/strings.h"
#include "loader/pe_image.h"

#include <d3d12.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <iostream>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

namespace gdk::app {
namespace {

struct Pm4Op {
  uint8_t op;
  const char* name;
};
// PM4 type-3 opcodes (GFX9/GFX10), as published in Mesa src/amd/common/sid.h.
constexpr Pm4Op kPm4Ops[] = {
    {0x10, "NOP"},           {0x12, "CLEAR_STATE"},      {0x13, "INDEX_BUFFER_SIZE"},
    {0x15, "DISPATCH_DIRECT"}, {0x16, "DISPATCH_INDIRECT"}, {0x20, "SET_PREDICATION"},
    {0x22, "COND_EXEC"},     {0x26, "INDEX_BASE"},       {0x27, "DRAW_INDEX_2"},
    {0x28, "CONTEXT_CONTROL"}, {0x2A, "INDEX_TYPE"},     {0x2C, "DRAW_INDIRECT_MULTI"},
    {0x2D, "DRAW_INDEX_AUTO"}, {0x2F, "NUM_INSTANCES"},  {0x33, "INDIRECT_BUFFER_CONST"},
    {0x37, "WRITE_DATA"},    {0x38, "DRAW_INDEX_INDIRECT_MULTI"}, {0x3C, "WAIT_REG_MEM"},
    {0x3F, "INDIRECT_BUFFER"}, {0x40, "COPY_DATA"},      {0x42, "PFP_SYNC_ME"},
    {0x46, "EVENT_WRITE"},   {0x47, "EVENT_WRITE_EOP"},  {0x49, "RELEASE_MEM"},
    {0x50, "DMA_DATA"},      {0x58, "ACQUIRE_MEM"},      {0x68, "SET_CONFIG_REG"},
    {0x69, "SET_CONTEXT_REG"}, {0x76, "SET_SH_REG"},     {0x77, "SET_SH_REG_OFFSET"},
    {0x79, "SET_UCONFIG_REG"},
};

const char* pm4_name(uint8_t op) {
  for (const auto& o : kPm4Ops)
    if (o.op == op) return o.name;
  return nullptr;
}

bool is_graphics_dll(std::string_view dll) {
  std::string d = normalize_dll_name(dll);
  return d.starts_with("d3d12") || d.starts_with("xg_") || d.starts_with("d3d11") || d.starts_with("dxgi");
}

void analyze_image(const std::filesystem::path& path) {
  auto file = pe::MappedFile::open(path);
  auto v = pe::ImageView::parse(file.data(), file.size(), pe::Layout::file);
  auto& out = std::cout;
  out << std::format("\n=== {}\n", path.filename().string());

  // IAT slot -> import name, for graphics DLLs (all DLLs counted for context).
  std::unordered_map<uint32_t, std::string> slots;
  size_t gfx_imports = 0;
  for (const auto& m : pe::parse_imports(v))
    for (const auto& s : m.symbols) {
      bool gfx = is_graphics_dll(m.dll);
      gfx_imports += gfx;
      if (gfx) slots[s.iat_rva] = normalize_dll_name(m.dll) + "!" + s.display();
    }

  // .pdata for function attribution.
  auto ex = pe::parse_exceptions(v);
  const RUNTIME_FUNCTION* funcs = ex.count ? v.get<RUNTIME_FUNCTION>(ex.rva, ex.count) : nullptr;
  auto function_of = [&](uint32_t rva) -> int64_t {
    if (!funcs) return -1;
    size_t lo = 0, hi = ex.count;
    while (lo < hi) {
      size_t mid = (lo + hi) / 2;
      if (funcs[mid].EndAddress <= rva) lo = mid + 1;
      else hi = mid;
    }
    return (lo < ex.count && funcs[lo].BeginAddress <= rva) ? int64_t(funcs[lo].BeginAddress) : -1;
  };

  std::map<std::string, std::pair<size_t, std::set<int64_t>>> xrefs;
  std::array<uint64_t, 256> pm4{};
  uint64_t exec_bytes = 0;

  for (const auto& sec : v.sections()) {
    if (!(sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) || !sec.SizeOfRawData) continue;
    const uint8_t* p = v.get<uint8_t>(sec.VirtualAddress, sec.SizeOfRawData);
    if (!p) continue;
    const size_t n = sec.SizeOfRawData;
    exec_bytes += n;
    for (size_t i = 0; i + 7 <= n; ++i) {
      // call/jmp qword [rip+d32]  (optionally REX.W-prefixed), mov r64, [rip+d32]
      size_t len = 0, disp_at = 0;
      if (p[i] == 0xFF && (p[i + 1] == 0x15 || p[i + 1] == 0x25)) {
        len = 6, disp_at = 2;
      } else if ((p[i] == 0x48 || p[i] == 0x4C) && p[i + 1] == 0x8B && (p[i + 2] & 0xC7) == 0x05) {
        len = 7, disp_at = 3;
      } else if (p[i] == 0x48 && p[i + 1] == 0xFF && (p[i + 2] == 0x15 || p[i + 2] == 0x25)) {
        len = 7, disp_at = 3;
      }
      if (len && !slots.empty()) {
        int32_t disp;
        std::memcpy(&disp, p + i + disp_at, 4);
        uint32_t target = uint32_t(int64_t(sec.VirtualAddress) + int64_t(i) + int64_t(len) + disp);
        if (auto it = slots.find(target); it != slots.end()) {
          auto& x = xrefs[it->second];
          ++x.first;
          x.second.insert(function_of(sec.VirtualAddress + uint32_t(i)));
        }
      }
      // PM4 type-3 header shape: [31:30]=3, count [29:16] small, [7:2]=0, predicate=0.
      uint32_t w;
      std::memcpy(&w, p + i, 4);
      if ((w & 0xC00000FD) == 0xC0000000 && ((w >> 16) & 0x3FFF) <= 0x100) ++pm4[(w >> 8) & 0xFF];
    }
  }

  // PM4-shaped values in non-executable sections (packet templates / tables).
  std::array<uint64_t, 256> pm4_data{};
  uint64_t data_bytes = 0;
  for (const auto& sec : v.sections()) {
    if ((sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) || !sec.SizeOfRawData) continue;
    const uint8_t* p = v.get<uint8_t>(sec.VirtualAddress, sec.SizeOfRawData);
    if (!p) continue;
    data_bytes += sec.SizeOfRawData;
    for (size_t i = 0; i + 4 <= sec.SizeOfRawData; i += 4) {  // dword-aligned in data
      uint32_t w;
      std::memcpy(&w, p + i, 4);
      if ((w & 0xC00000FD) == 0xC0000000 && ((w >> 16) & 0x3FFF) <= 0x100) ++pm4_data[(w >> 8) & 0xFF];
    }
  }

  // Standard (PC SDK) D3D12 interface IDs present anywhere in the file.
  struct Iid {
    const char* name;
    GUID id;
  };
  const Iid iids[] = {
      {"ID3D12Device", __uuidof(ID3D12Device)},
      {"ID3D12GraphicsCommandList", __uuidof(ID3D12GraphicsCommandList)},
      {"ID3D12CommandQueue", __uuidof(ID3D12CommandQueue)},
      {"ID3D12CommandAllocator", __uuidof(ID3D12CommandAllocator)},
      {"ID3D12Resource", __uuidof(ID3D12Resource)},
      {"ID3D12Heap", __uuidof(ID3D12Heap)},
      {"ID3D12Fence", __uuidof(ID3D12Fence)},
      {"ID3D12PipelineState", __uuidof(ID3D12PipelineState)},
      {"ID3D12RootSignature", __uuidof(ID3D12RootSignature)},
      {"ID3D12DescriptorHeap", __uuidof(ID3D12DescriptorHeap)},
      {"ID3D12QueryHeap", __uuidof(ID3D12QueryHeap)},
      {"ID3D12CommandSignature", __uuidof(ID3D12CommandSignature)},
      {"ID3D12Device1", __uuidof(ID3D12Device1)},
      {"ID3D12Device2", __uuidof(ID3D12Device2)},
      {"ID3D12Device3", __uuidof(ID3D12Device3)},
      {"ID3D12Device4", __uuidof(ID3D12Device4)},
      {"ID3D12Device5", __uuidof(ID3D12Device5)},
      {"ID3D12Device6", __uuidof(ID3D12Device6)},
      {"ID3D12Device7", __uuidof(ID3D12Device7)},
      {"ID3D12Device8", __uuidof(ID3D12Device8)},
      {"ID3D12Device9", __uuidof(ID3D12Device9)},
      {"ID3D12GraphicsCommandList1", __uuidof(ID3D12GraphicsCommandList1)},
      {"ID3D12GraphicsCommandList2", __uuidof(ID3D12GraphicsCommandList2)},
      {"ID3D12GraphicsCommandList3", __uuidof(ID3D12GraphicsCommandList3)},
      {"ID3D12GraphicsCommandList4", __uuidof(ID3D12GraphicsCommandList4)},
      {"ID3D12GraphicsCommandList5", __uuidof(ID3D12GraphicsCommandList5)},
      {"ID3D12GraphicsCommandList6", __uuidof(ID3D12GraphicsCommandList6)},
      {"ID3D12StateObject", __uuidof(ID3D12StateObject)},
      {"ID3D12StateObjectProperties", __uuidof(ID3D12StateObjectProperties)},
      {"ID3D12PipelineLibrary", __uuidof(ID3D12PipelineLibrary)},
  };

  out << std::format("  executable bytes: {:.1f} MiB, graphics imports: {}\n", exec_bytes / 1048576.0, gfx_imports);

  // Static TLS access pattern: `mov r64, gs:[0x58]` (65 REX.W 8B modrm(disp32,rm=100) 25 58 00 00 00)
  // versus RIP-relative reads of _tls_index. An image whose code hardwires index 0
  // (executables) has many array loads and few or no _tls_index reads.
  if (auto tls = pe::parse_tls(v); tls.present) {
    size_t gs_loads = 0, index_reads = 0;
    for (const auto& sec : v.sections()) {
      if (!(sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) || !sec.SizeOfRawData) continue;
      const uint8_t* p = v.get<uint8_t>(sec.VirtualAddress, sec.SizeOfRawData);
      if (!p) continue;
      for (size_t i = 0; i + 9 <= sec.SizeOfRawData; ++i) {
        if (p[i] == 0x65 && (p[i + 1] & 0xFB) == 0x48 && p[i + 2] == 0x8B && (p[i + 3] & 0xC7) == 0x04 &&
            p[i + 4] == 0x25 && p[i + 5] == 0x58 && p[i + 6] == 0 && p[i + 7] == 0 && p[i + 8] == 0)
          ++gs_loads;
        // mov r32, [rip+disp32] (8B /r, optional REX) targeting _tls_index
        size_t at = (p[i] >= 0x40 && p[i] <= 0x4F) ? i + 1 : i;
        if (at + 6 <= sec.SizeOfRawData && p[at] == 0x8B && (p[at + 1] & 0xC7) == 0x05 && tls.index_rva) {
          int32_t disp;
          std::memcpy(&disp, p + at + 2, 4);
          if (uint32_t(int64_t(sec.VirtualAddress) + int64_t(at) + 6 + disp) == tls.index_rva) ++index_reads;
        }
      }
    }
    // Code that honours _tls_index reads it once per array load (often a few extra
    // reads); any sizeable surplus of array loads is code assuming index 0.
    const size_t surplus = gs_loads > index_reads ? gs_loads - index_reads : 0;
    out << std::format("  static TLS: {} loads of gs:[0x58], {} reads of _tls_index{}\n", gs_loads, index_reads,
                       surplus > 16 ? std::format("  => ~{} sites hardwire TLS index 0", surplus) : "");
  }
  {
    std::string found, missing;
    for (const auto& i : iids) {
      size_t hits = 0;
      for (size_t k = 0; k + sizeof(GUID) <= file.size(); k += 4)
        if (std::memcmp(file.data() + k, &i.id, sizeof(GUID)) == 0) ++hits;
      (hits ? found : missing) += std::format(" {}{}", i.name, hits > 1 ? std::format("(x{})", hits) : "");
    }
    out << "  PC D3D12 IIDs present:" << (found.empty() ? " none" : found) << '\n';
    if (!missing.empty()) out << "  PC D3D12 IIDs absent: " << missing << '\n';
  }
  {
    uint64_t total = 0;
    std::string top;
    std::vector<std::pair<uint64_t, uint8_t>> r;
    for (const auto& o : kPm4Ops) {
      total += pm4_data[o.op];
      r.emplace_back(pm4_data[o.op], o.op);
    }
    std::sort(r.rbegin(), r.rend());
    for (size_t k = 0; k < 5; ++k)
      if (r[k].first) top += std::format(" {}={}", pm4_name(r[k].second), r[k].first);
    out << std::format("  PM4-shaped dwords in data sections ({:.1f} MiB): {}{}\n", data_bytes / 1048576.0, total, top);
  }
  if (!slots.empty()) {
    out << "  graphics import references (sites / distinct functions):\n";
    for (const auto& [name, x] : xrefs) out << std::format("    {:<56} {:>6} / {:>5}\n", name, x.first, x.second.size());
    for (const auto& [rva, name] : slots)
      if (!xrefs.count(name)) out << std::format("    {:<56} {:>6} / {:>5}\n", name, 0, 0);
  }

  // Noise floor: opcodes that are not defined PM4 type-3 packets.
  std::vector<uint64_t> noise;
  for (int op = 0; op < 256; ++op)
    if (!pm4_name(uint8_t(op))) noise.push_back(pm4[op]);
  std::sort(noise.begin(), noise.end());
  const double floor = std::max<double>(1.0, double(noise[noise.size() / 2]));
  const double mib = std::max(exec_bytes / 1048576.0, 1e-9);
  out << std::format("  PM4-shaped constants: undefined-opcode median {:.0f} ({:.1f}/MiB)\n", floor, floor / mib);
  uint64_t defined_total = 0;
  for (const auto& o : kPm4Ops) defined_total += pm4[o.op];
  out << std::format("  defined opcodes total {} ({:.1f}/MiB)\n", defined_total, defined_total / mib);
  std::vector<std::pair<uint64_t, uint8_t>> ranked;
  for (const auto& o : kPm4Ops) ranked.emplace_back(pm4[o.op], o.op);
  std::sort(ranked.rbegin(), ranked.rend());
  for (size_t k = 0; k < 10 && k < ranked.size(); ++k)
    out << std::format("    {:<28} {:>7}  ({:>7.1f}x noise)\n", pm4_name(ranked[k].second), ranked[k].first,
                       ranked[k].first / floor);
}

double entropy(const uint8_t* p, size_t n) {
  std::array<uint64_t, 256> h{};
  for (size_t i = 0; i < n; ++i) ++h[p[i]];
  double e = 0;
  for (auto c : h)
    if (c) {
      double q = double(c) / double(n);
      e -= q * std::log2(q);
    }
  return e;
}

size_t count_magic(const uint8_t* p, size_t n, const char* magic) {
  size_t c = 0;
  for (size_t i = 0; i + 4 <= n; ++i)
    if (std::memcmp(p + i, magic, 4) == 0) ++c;
  return c;
}

}  // namespace

int analyze_gfx(const std::vector<std::filesystem::path>& images) {
  for (const auto& p : images) analyze_image(p);
  return 0;
}

int analyze_archive(const std::filesystem::path& path) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) throw std::runtime_error(std::format("cannot open {}", path.string()));
  LARGE_INTEGER size{};
  GetFileSizeEx(f, &size);
  auto read_at = [&](uint64_t off, size_t n, std::vector<uint8_t>& buf) {
    buf.resize(n);
    OVERLAPPED ov{};
    ov.Offset = DWORD(off);
    ov.OffsetHigh = DWORD(off >> 32);
    DWORD got = 0;
    ReadFile(f, buf.data(), DWORD(n), &got, &ov);
    buf.resize(got);
  };

  std::vector<uint8_t> buf;
  read_at(0, 16, buf);
  std::string hex, ascii;
  for (uint8_t b : buf) {
    hex += std::format("{:02X} ", b);
    ascii += (b >= 0x20 && b < 0x7F) ? char(b) : '.';
  }
  std::cout << std::format("{}\n  size {} bytes\n  header {}  |{}|\n", path.string(), size.QuadPart, hex, ascii);

  constexpr int kSamples = 64;
  constexpr size_t kChunk = 256 * 1024;
  double emin = 9, emax = 0, esum = 0;
  size_t dxbc = 0, dxil = 0, sampled = 0;
  for (int s = 0; s < kSamples; ++s) {
    uint64_t off = uint64_t(size.QuadPart) / kSamples * s;
    read_at(off, kChunk, buf);
    if (buf.empty()) continue;
    double e = entropy(buf.data(), buf.size());
    emin = std::min(emin, e), emax = std::max(emax, e), esum += e;
    dxbc += count_magic(buf.data(), buf.size(), "DXBC");
    dxil += count_magic(buf.data(), buf.size(), "DXIL");
    sampled += buf.size();
  }
  // Full signature scan (streamed, 3-byte overlap) for files up to 4 GiB.
  bool full = uint64_t(size.QuadPart) <= (4ull << 30);
  // DXBC container layout (public, DirectXShaderCompiler DxilContainer.h):
  //   "DXBC" | digest[16] | u16 major, u16 minor | u32 size | u32 part_count | u32 offsets[]
  //   part: u32 fourcc | u32 size | data
  std::map<std::string, std::pair<size_t, uint64_t>> parts;  // fourcc -> (count, bytes)
  size_t containers = 0;
  auto tally_container = [&](const uint8_t* p, size_t avail) {
    if (avail < 32) return;
    uint32_t total, count;
    std::memcpy(&total, p + 24, 4);
    std::memcpy(&count, p + 28, 4);
    if (count == 0 || count > 64 || total > avail || 32 + size_t(count) * 4 > total) return;
    ++containers;
    for (uint32_t k = 0; k < count; ++k) {
      uint32_t off;
      std::memcpy(&off, p + 32 + k * 4, 4);
      if (size_t(off) + 8 > total) continue;
      uint32_t psize;
      std::memcpy(&psize, p + off + 4, 4);
      std::string cc;
      for (int c = 0; c < 4; ++c) {
        char ch = char(p[off + c]);
        cc += (ch >= 0x20 && ch < 0x7F) ? ch : '?';
      }
      auto& e = parts[cc];
      ++e.first;
      e.second += psize;
    }
  };
  if (full) {
    dxbc = dxil = 0;
    constexpr size_t kStream = 8u << 20;
    constexpr size_t kOverlap = 1u << 20;  // lets a container straddling a chunk boundary parse
    for (uint64_t off = 0; off < uint64_t(size.QuadPart); off += kStream - kOverlap) {
      read_at(off, kStream, buf);
      if (buf.size() < 4) break;
      const size_t fresh = (off + kStream >= uint64_t(size.QuadPart)) ? buf.size() : buf.size() - kOverlap;
      for (size_t i = 0; i + 4 <= fresh; ++i) {
        if (std::memcmp(buf.data() + i, "DXBC", 4) == 0) {
          ++dxbc;
          tally_container(buf.data() + i, buf.size() - i);
        } else if (std::memcmp(buf.data() + i, "DXIL", 4) == 0) {
          ++dxil;
        }
      }
      if (buf.size() < kStream) break;
    }
  }
  CloseHandle(f);
  std::cout << std::format("  sampled {} x {} KiB: entropy min {:.3f} avg {:.3f} max {:.3f} bits/byte\n", kSamples,
                           kChunk / 1024, emin, esum / kSamples, emax);
  std::cout << std::format("  'DXBC' container signatures: {}   'DXIL' part tags: {}  ({})\n", dxbc, dxil,
                           full ? "whole file" : "samples only");
  (void)sampled;
  if (containers) {
    std::cout << std::format("  parsed {} container(s); parts by fourcc (count, total bytes):\n", containers);
    for (const auto& [cc, e] : parts) std::cout << std::format("    {}  {:>4}  {:>10}\n", cc, e.first, e.second);
  }
  std::cout << (emin > 7.9 ? "  => uniformly high entropy: payload is compressed and/or encrypted; contents cannot be\n"
                             "     classified without decoding the archive (out of scope for gdkcompat).\n"
                           : "  => low-entropy regions present: some payload is stored uncompressed.\n");
  return 0;
}

}  // namespace gdk::app
