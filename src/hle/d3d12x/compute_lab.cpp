// (2026-12-23) `gdkcompat vk-compute-lab <capture folder> <pso[,pso...] | all> [rounds]`: runs dispatches that a game run captured
// (GDK_CAPTURE_DIR: dispatch_*_pso*.txt with their tables and buffers) through the game's own compute executor, without the game, and
// prints each one's GPU time. The title memory a dispatch names is committed at its own addresses and holds the captured bytes, zero
// where nothing was captured; textures its tables name become host images. Every executor switch (GDK_EXEC_...) works as in a run, so a
// change to the translator or the executor is measured in seconds, on the programs the story really dispatches.
// GDK_LAB_GROUPS=XxYxZ replaces the captured group count; GDK_LAB_WAIT_S (default 90) bounds the wait for a pipeline.
// The times are the programs' own: the passes read zero textures, so a loop that ends early on empty input ends early here too, unless
// GDK_LAB_IMAGES names a frame capture (see lab_load_images).
#include "hle/d3d12x/compute_lab.h"

#include <chrono>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <functional>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "hle/d3d12x/compute_images.h"
#include "hle/d3d12x/lab_scene.h"
#include "hle/d3d12x/lean_bind.h"
#include "hle/d3d12x/replay.h"
#include "hle/vkhost/fault.h"
#include "hle/vkhost/gpuva.h"
#include "hle/vkhost/vkhost.h"
#include "hle/xg/xg.h"

namespace gdk::hle::d3d12x::replay {
namespace {
using Bytes = std::vector<uint8_t>;
constexpr uint64_t kBlock = 0x10000;

Bytes read_file(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(f), {});
}
// Title memory [a, a + n) committed at its own address (64 KiB blocks) and visible to the GPU. Blocks another part of this process owns
// are left alone (counted in g_taken).
std::map<uint64_t, bool> g_blocks;
uint64_t g_committed = 0, g_taken = 0;
// The title's command and table memory lies between 256 MiB and 2 GiB, where the driver and the C runtime may put blocks of their own:
// these addresses are reserved before anything else runs.
constexpr uint64_t kLowFrom = 0x10000000, kLowTo = 0x80000000, kLowPiece = 0x1000000;
bool g_low[(kLowTo - kLowFrom) / kLowPiece] = {};
void reserve_low() {
  for (uint64_t at = kLowFrom; at < kLowTo; at += kLowPiece) g_low[(at - kLowFrom) / kLowPiece] = VirtualAlloc(reinterpret_cast<void*>(at), kLowPiece, MEM_RESERVE, PAGE_READWRITE) != nullptr;
}
void* allocate(uint64_t at, uint64_t n) {
  const auto low = [](uint64_t a) { return a >= kLowFrom && a < kLowTo && g_low[(a - kLowFrom) / kLowPiece]; };
  uint64_t reserved = 0, pieces = 0;
  for (uint64_t a = at & ~(kLowPiece - 1); a < at + n; a += kLowPiece) ++pieces, reserved += low(a);
  if (reserved && reserved != pieces) return nullptr;  // (the caller goes block by block)
  return VirtualAlloc(reinterpret_cast<void*>(at), size_t(n), reserved ? MEM_COMMIT : MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}
void commit(uint64_t a, uint64_t n) {
  if (!a || !n) return;
  const uint64_t lo = a & ~(kBlock - 1), hi = (a + n + kBlock - 1) & ~(kBlock - 1);
  for (uint64_t at = lo; at < hi;) {
    if (g_blocks.contains(at)) { at += kBlock; continue; }
    uint64_t end = at;
    while (end < hi && !g_blocks.contains(end)) end += kBlock;
    if (allocate(at, end - at)) {
      for (uint64_t b = at; b < end; b += kBlock) g_blocks[b] = true;
      g_committed += end - at;
      vkhost::gpuva::mirror(reinterpret_cast<void*>(at), size_t(end - at));
    } else {
      for (uint64_t b = at; b < end; b += kBlock) {
        const bool ok = allocate(b, kBlock) != nullptr;
        g_blocks[b] = ok;
        if (ok) g_committed += kBlock, vkhost::gpuva::mirror(reinterpret_cast<void*>(b), size_t(kBlock));
        else ++g_taken;
      }
    }
    at = end;
  }
}
void place(uint64_t a, const Bytes& b) {
  commit(a, b.size());
  for (uint64_t at = a; at < a + b.size();) {
    const uint64_t end = std::min<uint64_t>((at & ~(kBlock - 1)) + kBlock, a + b.size());
    if (g_blocks[at & ~(kBlock - 1)]) std::memcpy(reinterpret_cast<void*>(at), b.data() + (at - a), size_t(end - at));
    at = end;
  }
}
struct Format { DXGI_FORMAT dxgi; bool uav; };
Format format_of(uint32_t f) {  // GFX10 image format numbers, as d3d12x.cpp's table
  switch (f) {
    case 1: return {DXGI_FORMAT_R8_UNORM, true};
    case 5: return {DXGI_FORMAT_R8_UINT, true};
    case 7: return {DXGI_FORMAT_R16_UNORM, true};
    case 11: return {DXGI_FORMAT_R16_UINT, true};
    case 13: return {DXGI_FORMAT_R16_FLOAT, true};
    case 14: return {DXGI_FORMAT_R8G8_UNORM, true};
    case 20: return {DXGI_FORMAT_R32_UINT, true};
    case 22: return {DXGI_FORMAT_R32_FLOAT, true};
    case 23: return {DXGI_FORMAT_R16G16_UNORM, true};
    case 27: return {DXGI_FORMAT_R16G16_UINT, true};
    case 29: return {DXGI_FORMAT_R16G16_FLOAT, true};
    case 36: return {DXGI_FORMAT_R11G11B10_FLOAT, true};
    case 50: return {DXGI_FORMAT_R10G10B10A2_UNORM, true};
    case 56: return {DXGI_FORMAT_R8G8B8A8_UNORM, true};
    case 60: return {DXGI_FORMAT_R8G8B8A8_UINT, true};
    case 62: return {DXGI_FORMAT_R32G32_UINT, true};
    case 64: return {DXGI_FORMAT_R32G32_FLOAT, true};
    case 65: return {DXGI_FORMAT_R16G16B16A16_UNORM, true};
    case 69: return {DXGI_FORMAT_R16G16B16A16_UINT, true};
    case 71: return {DXGI_FORMAT_R16G16B16A16_FLOAT, true};
    case 75: return {DXGI_FORMAT_R32G32B32A32_UINT, true};
    case 77: return {DXGI_FORMAT_R32G32B32A32_FLOAT, true};
    case 130: return {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, true};
    case 132: return {DXGI_FORMAT_R9G9B9E5_SHAREDEXP, true};
    case 169: return {DXGI_FORMAT_BC1_UNORM, false};
    case 170: return {DXGI_FORMAT_BC1_UNORM_SRGB, false};
    case 173: return {DXGI_FORMAT_BC3_UNORM, false};
    case 174: return {DXGI_FORMAT_BC3_UNORM_SRGB, false};
    case 175: return {DXGI_FORMAT_BC4_UNORM, false};
    case 177: return {DXGI_FORMAT_BC5_UNORM, false};
    case 179: return {DXGI_FORMAT_BC6H_UF16, false};
    case 181: return {DXGI_FORMAT_BC7_UNORM, false};
    case 182: return {DXGI_FORMAT_BC7_UNORM_SRGB, false};
    default: return {DXGI_FORMAT_UNKNOWN, false};
  }
}
// The buffers and textures 8-dword descriptors at [bytes] name: memory committed, textures registered as the title's resources.
void name_resources(const Bytes& bytes, uint32_t& buffers, uint32_t& textures) {
  for (size_t off = 0; off + 32 <= bytes.size(); off += 32) {
    uint32_t w[8];
    std::memcpy(w, bytes.data() + off, sizeof w);
    if ((w[3] >> 30) == 0) {
      const uint64_t base = uint64_t(w[0]) | uint64_t(w[1] & 0xFFFF) << 32;
      const uint32_t stride = (w[1] >> 16) & 0x3FFF;
      const bool raw = ((w[3] >> 28) & 3) == 3;
      if (base < 0x10000 || !w[2] || base >> 40) continue;
      commit(base, std::min<uint64_t>(stride && !raw ? uint64_t(w[2]) * stride : w[2], 64ull << 20));
      ++buffers;
      continue;
    }
    const uint32_t type = w[3] >> 28;
    const uint64_t base = tsharp_address(w);
    if (type < 8 || type == 12 || type > 13 || base < 0x10000 || base >> 40) continue;
    const Format f = format_of((w[1] >> 20) & 0x1FF);
    if (f.dxgi == DXGI_FORMAT_UNKNOWN) continue;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = type == 8 ? D3D12_RESOURCE_DIMENSION_TEXTURE1D : type == 10 ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = (((w[2] & 0xFFF) << 2) | (w[1] >> 30)) + 1u;
    desc.Height = type == 8 ? 1 : ((w[2] >> 14) & 0x3FFF) + 1u;
    desc.DepthOrArraySize = UINT16(type == 10 || type == 13 ? (w[4] & 0x1FFF) + 1u : type == 11 ? 6u : 1u);
    static std::map<uint64_t, uint32_t> most;  // levels, by surface
    uint32_t& levels = most[base];
    levels = std::max(levels, ((w[3] >> 16) & 0xF) + 1u);
    desc.MipLevels = UINT16(levels), desc.SampleDesc.Count = 1, desc.Format = f.dxgi;
    if (f.uav) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    note_title_resource(base, desc, 0);
    xg::TextureLayoutInfo li{};
    const char* why = nullptr;
    if (!f.uav) commit(base, xg::texture_layout_info(desc, li, &why) ? std::min<uint64_t>(li.size, 64ull << 20) : kBlock);
    ++textures;
  }
}
uint64_t fnv(const Bytes& b) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (uint8_t x : b) h = (h ^ x) * 0x100000001b3ull;
  return h;
}
void set_default(const char* name, const char* value) {
  if (!std::getenv(name)) _putenv_s(name, value), SetEnvironmentVariableA(name, value);
}
struct Captured {
  Dispatch d;
  Bytes program;
  uint32_t instructions = 0, threads = 0, buffers = 0, textures = 0;
  struct Part { uint64_t key = 0; bool depth = false; Bytes contents; };
  std::vector<Part> parts;                              // (2026-12-26) its surfaces, as the game had them (record_inputs.inl)
  std::vector<std::pair<uint64_t, uint64_t>> recorded;  // its memory: address, bytes
};
bool load(const std::filesystem::path& txt, Captured& c, std::string& why) {
  std::ifstream in(txt);
  if (!in) return why = "cannot be read", false;
  const auto dir = txt.parent_path();
  const std::string stem = txt.stem().string();
  std::vector<Bytes> named;
  std::vector<std::pair<uint64_t, Bytes>> own;  // the dispatch's tables and buffers
  std::vector<TitleResourceInfo> resources;
  std::ifstream blocks;
  for (std::string l; std::getline(in, l);) {
    unsigned a = 0, b = 0, e = 0;
    unsigned long long at = 0, n = 0;
    char file[256] = {};
    if (std::sscanf(l.c_str(), "groups %u %u %u", &a, &b, &e) == 3) c.d.groups[0] = a, c.d.groups[1] = b, c.d.groups[2] = e;
    else if (std::sscanf(l.c_str(), "pso %u (device slot %u", &a, &b) == 2) c.d.pso_id = a, c.d.pso_slot = int(b);
    else if (l.starts_with("program: ")) {
      if (const auto p = l.find(", threads "); p != std::string::npos && std::sscanf(l.c_str() + p, ", threads %ux%ux%u", &a, &b, &e) == 3) c.threads = a * b * e;
      if (const auto p = l.find("true, "); p != std::string::npos) c.instructions = uint32_t(std::strtoul(l.c_str() + p + 6, nullptr, 10));
    } else if (l.starts_with("params:")) {
      for (size_t p = 7; (p = l.find(' ', p)) != std::string::npos && p + 3 < l.size() + 1; ++p) {
        const char* kinds = "TKCSU";
        if (const char* k = std::strchr(kinds, l[p + 1]); k && *k) c.d.params.push_back({uint32_t(k - kinds), uint32_t(std::strtoul(l.c_str() + p + 3, nullptr, 10))});
      }
    } else if (std::sscanf(l.c_str(), "argument dwords %u", &a) == 1) {
      c.d.arg_dwords = a;
      std::istringstream s(l.substr(l.find("s4..:") + 5));
      std::string x;
      for (uint32_t k = 0; k < c.d.user.size() && s >> x; ++k) c.d.user[k] = uint32_t(std::strtoul(x.c_str(), nullptr, 16));
    } else if (std::sscanf(l.c_str(), "table %u at 0x%llx: %255s", &a, &at, file) == 3 && std::strstr(file, ".bin")) {
      c.d.tables.push_back(at);
      const Bytes t = read_file(dir / file);
      place(at, t), named.push_back(t), own.push_back({at, t});
      if (!g_blocks[at & ~(kBlock - 1)]) return why = std::format("the memory of its table at 0x{:x} belongs to another part of this process", at), false;
    } else if (std::sscanf(l.c_str(), "table %u slot %u V# payload at 0x%llx: %llu bytes", &a, &b, &at, &n) == 4 && l.find("unreadable") == std::string::npos) {
      own.push_back({at, read_file(dir / std::format("{}_table{}_v{}_data.bin", stem, a, b))});
      place(at, own.back().second);
    } else if (std::sscanf(l.c_str(), "root buffer s%u at 0x%llx: %255s", &a, &at, file) == 3 || std::sscanf(l.c_str(), "buffer at 0x%llx: %255s", &at, file) == 2) {
      place(at, read_file(dir / file));
    } else if (unsigned long long from = 0; std::sscanf(l.c_str(), "memory 0x%llx + %llu at %llu", &at, &n, &from) == 3) {  // (2026-12-26) record_inputs.inl
      Bytes one;
      one.resize(size_t(n));
      if (!blocks.is_open()) blocks.open(dir / "blocks.bin", std::ios::binary);
      blocks.clear();
      blocks.seekg(std::streamoff(from));
      blocks.read(reinterpret_cast<char*>(one.data()), std::streamsize(one.size()));
      place(at, one), c.recorded.push_back({at, n});
    } else if (std::sscanf(l.c_str(), "zeros 0x%llx + %llu", &at, &n) == 2) {
      Bytes none;
      none.resize(size_t(n));
      place(at, none), c.recorded.push_back({at, n});
    } else if (std::sscanf(l.c_str(), "resource 0x%llx %u: %255s", &at, &a, file) == 3 && std::strlen(file) == 2 * sizeof(D3D12_RESOURCE_DESC)) {
      TitleResourceInfo r;
      r.address = at, r.initial_layout = a;
      for (size_t k = 0; k < sizeof r.desc; ++k) {
        const char digits[3] = {file[2 * k], file[2 * k + 1], 0};
        reinterpret_cast<uint8_t*>(&r.desc)[k] = uint8_t(std::strtoul(digits, nullptr, 16));
      }
      resources.push_back(r);
    } else if (char kind[16] = {}; std::sscanf(l.c_str(), "surface 0x%llx %15s %*ux%*ux%*u format %*d: %255s", &at, kind, file) == 3) {
      c.parts.push_back({at, kind[0] == 'd', read_file(dir / file)});
    } else if (std::sscanf(l.c_str(), "stencil 0x%llx of 0x%llx", &at, &n) == 2) {
      lab_note_stencil(at, n);
    } else if (std::sscanf(l.c_str(), "heap at 0x%llx, %llu bytes: %255s", &at, &n, file) == 3) {
      c.d.resource_heap_start = at, c.d.resource_heap_bytes = n;
      place(at, read_file(dir / file));
      commit(at, n);
    }
  }
  // The heap's file holds what the heap held when it was captured first; the tables of later dispatches lie in it, so the dispatch's own
  // memory goes on top (54520 and 52375 ran with other dispatches' descriptors and wrote nothing, 2026-12-23).
  for (auto it = own.rbegin(); it != own.rend(); ++it) place(it->first, it->second);
  for (const auto& t : named) name_resources(t, c.buffers, c.textures);
  for (const auto& r : resources) note_title_resource(r.address, r.desc, r.initial_layout);  // as the title made them, not guessed from a T#
  c.program = read_file(dir / std::format("pso{}.kind6", c.d.pso_id));
  const Bytes state = read_file(dir / std::format("pso{}.kind0", c.d.pso_id));
  if (c.program.empty() || state.size() < sizeof c.d.state) return why = "its program was not captured", false;
  std::memcpy(c.d.state, state.data(), sizeof c.d.state);
  c.d.has_state = true;
  c.d.program = reinterpret_cast<uint64_t>(c.program.data()), c.d.program_bytes = c.program.size(), c.d.program_hash = fnv(c.program);
  if (const char* g = std::getenv("GDK_LAB_GROUPS")) std::sscanf(g, "%ux%ux%u", &c.d.groups[0], &c.d.groups[1], &c.d.groups[2]);
  return true;
}
// ---- GDK_LAB_COMPARE=<n>: both forms of each program on the same inputs, n patterns in the images it reads ----
using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;
struct Output {
  std::vector<std::pair<uint64_t, Bytes>> memory;
  std::vector<LabSurface> surfaces;
  double ms = -1;
};
// (2026-12-23) What keeps the graphics chip busy for two seconds makes Windows restart its driver: the screen flashes, and windows of other programs may
// be drawn wrongly afterwards. The lab ends with the first such program; before, it went on and hung the chip again with the next one, every five seconds.
void waited(uint32_t pso, std::chrono::steady_clock::time_point since) {
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
  static const double most = [] { const char* v = std::getenv("GDK_LAB_MAX_MS"); return v && *v ? std::strtod(v, nullptr) : 1900.0; }();
  if (ms < most && !vkhost::fault::lost.load()) return;
  std::printf("%7u  STOPPED: the graphics chip was busy with this program for %.0f ms%s. The lab ends here.\n", pso, ms, vkhost::fault::lost.load() ? " and the device is lost" : "");
  std::fflush(stdout);
  _exit(7);
}
bool run_form(const Dispatch& d, int lean, double wait_s, Ranges* written, std::string& why) {
  lab_set_lean(lean);
  const ULONGLONG start = GetTickCount64();
  for (;;) {
    ListTally t;
    dispatch(d, t);
    if (t.executed) {
      if (written) *written = lab_written();
      const auto since = std::chrono::steady_clock::now();
      flush_compute();
      waited(d.pso_id, since);
      return true;
    }
    why = lab_last_refusal();
    const bool later = why.find("compiling") != std::string::npos || why.find("waiting") != std::string::npos || why.find("compile slot") != std::string::npos;
    if (!later || double(GetTickCount64() - start) > wait_s * 1000) return false;
    Sleep(20);
  }
}
void copy_out(const Ranges& r, std::vector<std::pair<uint64_t, Bytes>>& to) {
  to.clear();
  for (const auto& [lo, hi] : r)
    for (uint64_t at = lo; at < hi;) {
      const uint64_t end = std::min<uint64_t>((at & ~(kBlock - 1)) + kBlock, hi);
      if (const auto b = g_blocks.find(at & ~(kBlock - 1)); b != g_blocks.end() && b->second) to.push_back({at, Bytes(reinterpret_cast<const uint8_t*>(at), reinterpret_cast<const uint8_t*>(end))});
      at = end;
    }
}
void copy_in(const std::vector<std::pair<uint64_t, Bytes>>& from) {
  for (const auto& [at, b] : from) std::memcpy(reinterpret_cast<void*>(at), b.data(), b.size());
}
float half(uint32_t h) {
  const uint32_t e = (h >> 10) & 31, m = h & 1023;
  const float v = e == 31 ? (m ? std::nanf("") : INFINITY) : e ? std::ldexp(float(m + 1024), int(e) - 25) : std::ldexp(float(m), -24);
  return h & 0x8000 ? -v : v;
}
bool near_f(float a, float b, float rel, float abs) { return (a != a && b != b) || a == b || std::fabs(a - b) <= std::max(abs, rel * std::max(std::fabs(a), std::fabs(b))); }
// 0 the same, 1 close (rounding: as a float, two halves, packed fields or a count off by one), 2 different
int word_diff(uint32_t a, uint32_t b) {
  if (a == b) return 0;
  const float x = std::bit_cast<float>(a), y = std::bit_cast<float>(b);
  if (near_f(x, y, 2e-3f, 1e-7f) && (std::fabs(x) > 1e-30f || std::fabs(y) > 1e-30f || (a & 0x7FFFFFFF) == 0 || (b & 0x7FFFFFFF) == 0)) return 1;
  if (a - b == 1 || b - a == 1) return 1;
  if (near_f(half(a & 0xFFFF), half(b & 0xFFFF), 6e-3f, 2e-4f) && near_f(half(a >> 16), half(b >> 16), 6e-3f, 2e-4f)) return 1;
  bool bytes = true;
  for (int k = 0; k < 32; k += 8) bytes = bytes && std::abs(int((a >> k) & 255) - int((b >> k) & 255)) <= 1;
  return bytes ? 1 : 2;
}
// (2026-12-25) Words of memory: small whole numbers are counts and indices there, no nearly equal floats. 0 pieces against 2 counted as "close", and the title's test of
// bodies (52519) as right. One more or less is a rounded value, unless it is something against nothing.
// (2026-12-29) Nor is a flag against nothing "close", as a float it is only a very small one: 2,080 tiles whose mark 0x10000 was lost (52005) counted as a match.
constexpr bool lost_flag(uint32_t a, uint32_t b) { return a != b && !(a & 0x7F800000) && !(b & 0x7F800000) && (!(a & 0x7FFFFFFF) || !(b & 0x7FFFFFFF)); }
static_assert(lost_flag(0x10000, 0) && lost_flag(0, 0x10000) && lost_flag(1, 0) && !lost_flag(0x10000, 0x10000) && !lost_flag(0x33800000, 0) && !lost_flag(0x10000, 0x10001) && !lost_flag(0x3F800000, 0x3F800001));
int memory_diff(uint32_t a, uint32_t b) {
  if (lost_flag(a, b)) return 2;
  if (a != b && a < 1024 && b < 1024) return a && b && (a - b == 1 || b - a == 1) ? 1 : 2;
  return word_diff(a, b);
}
int word_diff(uint32_t a, uint32_t b, VkFormat f) {
  if (a == b) return 0;
  if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32) return std::abs(int(a & 2047) - int(b & 2047)) <= 3 && std::abs(int((a >> 11) & 2047) - int((b >> 11) & 2047)) <= 3 && std::abs(int(a >> 22) - int(b >> 22)) <= 3 ? 1 : 2;
  if (f == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f == VK_FORMAT_A2R10G10B10_UNORM_PACK32)
    return std::abs(int(a & 1023) - int(b & 1023)) <= 1 && std::abs(int((a >> 10) & 1023) - int((b >> 10) & 1023)) <= 1 && std::abs(int((a >> 20) & 1023) - int((b >> 20) & 1023)) <= 1 ? 1 : 2;
  return word_diff(a, b);
}
void compare(const Captured& c, int seeds, double wait_s) {
  std::string why;
  Ranges w, w2;
  const uint32_t pso = c.d.pso_id;
  const std::string groups = std::format("{}x{}x{}", c.d.groups[0], c.d.groups[1], c.d.groups[2]);
  // (2026-12-25) The memory as it was before anything ran: a program whose result does not depend on what it wrote before used to count as "nothing written".
  // (2026-12-26) All of it: behind the first 512 MiB the results of the first runs stayed, and every later run "wrote nothing". A block of zeros is kept as an empty one.
  std::map<uint64_t, Bytes> untouched;
  static const Bytes nothing = [] { Bytes b; b.resize(size_t(kBlock)); return b; }();
  for (const auto& [at, own] : g_blocks) {
    if (!own || untouched.size() >= 65536) continue;
    const auto* const p = reinterpret_cast<const uint8_t*>(at);
    Bytes& kept = untouched[at];
    if (std::memcmp(p, nothing.data(), nothing.size())) kept.assign(p, p + kBlock);
  }
  // (2026-12-26) Its surfaces as the game had them: all of them in the first round (seed 0), later the colours are patterns and only the depth stays.
  lab_set_memory(c.recorded);
  const auto recorded = [&](bool all) {
    for (const auto& p : c.parts) if (all || p.depth) lab_restore_surface(p.key, p.depth, p.contents);
  };
  const auto fill = [&](int seed) { lab_fill_surfaces(uint32_t(seed)), recorded(!seed); };
  if (!run_form(c.d, 2, wait_s, &w2, why)) { std::printf("%7u %12s  no lean form: %s\n", pso, groups.c_str(), why.substr(0, 170).c_str()); return; }
  for (int k = 0; k < 5; ++k) recorded(true), run_form(c.d, 2, wait_s, nullptr, why);  // images it finds at run time are bound two dispatches after they were asked for
  const double lean_ms = lab_gpu_ms(pso);
  if (!run_form(c.d, 0, wait_s, &w, why)) { std::printf("%7u %12s  no whole-wave form: %s\n", pso, groups.c_str(), why.substr(0, 170).c_str()); return; }
  const double wave_ms = lab_gpu_ms(pso);
  w.insert(w.end(), w2.begin(), w2.end());
  std::sort(w.begin(), w.end());
  Ranges all;
  for (const auto& [lo, hi] : w)
    if (!all.empty() && lo <= all.back().second) all.back().second = std::max(all.back().second, hi);
    else all.push_back({lo, hi});
  for (const auto& [at, was] : untouched) std::memcpy(reinterpret_cast<void*>(at), was.empty() ? nothing.data() : was.data(), size_t(kBlock));
  std::vector<std::pair<uint64_t, Bytes>> before;
  copy_out(all, before);
  uint64_t n[3] = {}, changed = 0, total = 0, self = 0, self_lean = 0;  // self: words in which two runs of the whole-wave form differ; of the fast one
  uint64_t ones = 0;  // of the close ones in memory: whole numbers under 1024, one apart. A count that is one off may be a rounded float or a lost entry
  std::set<uint32_t> values;  // written by the whole-wave form (up to 4096 are counted)
  std::vector<std::string> notes;
  for (int seed = 0; seed < seeds; ++seed) {
    Output o[2], again;
    std::vector<LabSurface> start;
    copy_in(before);
    fill(seed);
    if (run_form(c.d, 0, wait_s, nullptr, why)) copy_out(all, again.memory), again.surfaces = lab_read_surfaces();
    for (int form = 0; form < 2; ++form) {
      copy_in(before);
      fill(seed);
      if (!form) start = lab_read_surfaces();
      if (!run_form(c.d, form ? 2 : 0, wait_s, nullptr, why)) { std::printf("%7u %12s  form %d did not run again: %s\n", pso, groups.c_str(), form, why.substr(0, 150).c_str()); copy_in(before); return; }
      copy_out(all, o[form].memory), o[form].surfaces = lab_read_surfaces();
      // (2026-12-25) GDK_LAB_SAVE=<folder>: what each form left in memory, one file per 64 KiB, for a check against values worked out by hand
      if (const char* to = std::getenv("GDK_LAB_SAVE"); to && *to && seed == 0)
        for (const auto& [at, bytes] : o[form].memory) std::ofstream(std::format("{}/{}_{}_{:x}.bin", to, pso, form ? "lean" : "wave", at), std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }
    Output twice;  // (2026-12-26) the fast form once more: what differs between two of its own runs says nothing against it
    copy_in(before);
    fill(seed);
    if (run_form(c.d, 2, wait_s, nullptr, why)) copy_out(all, twice.memory), twice.surfaces = lab_read_surfaces();
    copy_in(before);
    // (2026-12-26) GDK_LAB_DIFF=<folder>: the 64 KiB blocks in which the forms differ, as they were and as each left them (at most 64), for tools that look at more than single words
    if (const char* to = std::getenv("GDK_LAB_DIFF"); to && *to && seed == 0)
      for (size_t k = 0, kept = 0; k < before.size() && k < o[0].memory.size() && k < o[1].memory.size() && kept < 64; ++k) {
        if (o[0].memory[k].second == o[1].memory[k].second) continue;
        ++kept;
        const auto save = [&](const char* which, const Bytes& b) {
          std::ofstream(std::format("{}/{}_{}_{:x}.bin", to, pso, which, before[k].first), std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
        };
        save("before", before[k].second), save("wave", o[0].memory[k].second), save("lean", o[1].memory[k].second);
      }
    const auto words = [&](const Bytes& s, const Bytes& a, const Bytes& b, VkFormat f, const std::function<std::string(size_t)>& where) {
      uint64_t bad = 0;
      size_t first = 0;
      for (size_t k = 0; k + 4 <= a.size() && k + 4 <= b.size() && k + 4 <= s.size(); k += 4) {
        uint32_t x, y, z;
        std::memcpy(&x, a.data() + k, 4), std::memcpy(&y, b.data() + k, 4), std::memcpy(&z, s.data() + k, 4);
        ++total;
        if (x == z && y == z) continue;
        ++changed;
        if (values.size() < 4096) values.insert(x);
        const int r = f == VK_FORMAT_UNDEFINED ? memory_diff(x, y) : word_diff(x, y, f);
        ++n[r];
        if (r == 1 && f == VK_FORMAT_UNDEFINED && x < 1024 && y < 1024) ++ones;
        if (r == 2 && !bad++) first = k;
      }
      if (bad && notes.size() < 6) {
        uint32_t x, y, z;
        std::memcpy(&x, a.data() + first, 4), std::memcpy(&y, b.data() + first, 4), std::memcpy(&z, s.data() + first, 4);
        notes.push_back(std::format("seed {} {}: {} words differ, first +0x{:x}: whole-wave {:08x} ({:g}), lean {:08x} ({:g}), before {:08x}", seed, where(first), bad, first, x, std::bit_cast<float>(x), y,
                                    std::bit_cast<float>(y), z));
      }
    };
    const auto unlike = [&](const Bytes& a, const Bytes& b) {
      uint64_t bad = 0;
      for (size_t k = 0; k + 4 <= a.size() && k + 4 <= b.size(); k += 4) bad += std::memcmp(a.data() + k, b.data() + k, 4) != 0;
      return bad;
    };
    for (size_t k = 0; k < o[0].memory.size() && k < again.memory.size(); ++k) self += unlike(o[0].memory[k].second, again.memory[k].second);
    for (size_t k = 0; k < o[0].surfaces.size() && k < again.surfaces.size(); ++k)
      if (o[0].surfaces[k].key == again.surfaces[k].key) self += unlike(o[0].surfaces[k].texels, again.surfaces[k].texels);
    for (size_t k = 0; k < o[1].memory.size() && k < twice.memory.size(); ++k) self_lean += unlike(o[1].memory[k].second, twice.memory[k].second);
    for (size_t k = 0; k < o[1].surfaces.size() && k < twice.surfaces.size(); ++k)
      if (o[1].surfaces[k].key == twice.surfaces[k].key) self_lean += unlike(o[1].surfaces[k].texels, twice.surfaces[k].texels);
    for (size_t k = 0; k < o[0].memory.size() && k < o[1].memory.size(); ++k)
      words(before[k].second, o[0].memory[k].second, o[1].memory[k].second, VK_FORMAT_UNDEFINED, [&](size_t) { return std::format("memory 0x{:x}", before[k].first); });
    for (size_t k = 0; k < o[0].surfaces.size() && k < o[1].surfaces.size() && k < start.size(); ++k) {
      const auto& s = o[0].surfaces[k];
      if (o[1].surfaces[k].key != s.key || start[k].key != s.key) continue;
      words(start[k].texels, s.texels, o[1].surfaces[k].texels, s.format, [&](size_t at) {
        const size_t px = at / std::max(1u, s.texel_bytes);
        return std::format("image 0x{:x} {}x{}x{} format {} texel ({}, {}, {})", s.key, s.width, s.height, s.depth, int(s.format), px % s.width, px / s.width % s.height, px / s.width / s.height);
      });
    }
  }
  std::string lost;  // memory the fast form asked for and nobody recorded: such a comparison is about less than the game's work
  size_t lost_n = 0;
  for (const uint32_t p : lab_asked(pso)) {
    bool here = false;
    for (uint64_t b = uint64_t(p) << 21, z = (uint64_t(p) + 1) << 21; b < z && !here; b += kBlock) here = g_blocks.contains(b);
    if (!here && ++lost_n <= 4) lost += std::format(" 0x{:x}", uint64_t(p) << 21);
  }
  uint64_t recorded_bytes = 0;
  for (const auto& r : c.recorded) recorded_bytes += r.second;
  std::printf("%7u %12s %6u  %s  written %llu words: same %llu, close %llu, different %llu (%.3f%%), %s%zu values, whole-wave against itself %llu  lean %.3f ms, whole-wave %.3f ms, lean against itself %llu; %zu surfaces, %llu MiB recorded%s\n", pso, groups.c_str(), c.instructions,
              !changed ? "NOTHING WRITTEN" : n[2] == 0 ? "MATCH" : n[2] * 1000 < changed ? "NEARLY " : "DIFFERS", static_cast<unsigned long long>(changed), static_cast<unsigned long long>(n[0]),
              static_cast<unsigned long long>(n[1]), static_cast<unsigned long long>(n[2]), changed ? 100.0 * double(n[2]) / double(changed) : 0.0,
              values.size() >= 4096 ? ">= " : "", values.size(), static_cast<unsigned long long>(self), lean_ms, wave_ms, static_cast<unsigned long long>(self_lean), c.parts.size(),
              static_cast<unsigned long long>(recorded_bytes >> 20), std::format("; {} counts one apart{}", ones, lost_n ? std::format("; NOT RECORDED: {} pieces of memory:{}", lost_n, lost) : "").c_str());
  for (const auto& t : notes) std::printf("          %s\n", t.c_str());
  std::fflush(stdout);
}
// ---- GDK_LAB_FRAMES=<n>: the dispatches asked for as one frame, n times, with the test scene (lab_scene.h) in what the title's upscaler reads. With
// GDK_UPSCALER=light GDK_LAB_UPSCALER_READY=1 only its first and last pass are needed. The last frame is compared with the exact picture ----
int frames(std::vector<Captured>& chain, int n, double wait_s) {
  namespace sc = scene;
  int bad = 0;
  std::vector<sc::V3> low, exact, plain, got;
  std::vector<uint16_t> c16(size_t(sc::w) * sc::h * 4), m16(size_t(sc::w) * sc::h * 2);
  std::vector<float> z32(size_t(sc::w) * sc::h);
  const auto bytes = [](const auto& v) { return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(v.data()), v.size() * sizeof v[0]); };
  struct Case { const char* name; float cx, cy, boat; };
  for (const Case& cs : {Case{"still", 0, 0, 0}, Case{"camera turning", 5.3f, 0.7f, 0}, Case{"camera and boat", 2.6f, -0.4f, 7.7f}}) {
    std::vector<double> total;
    sc::Scene s{};
    for (int f = 0; f < n; ++f) {
      s = {cs.cx * float(f), cs.cy * float(f), 400 + cs.boat * float(f), cs.cx, cs.cy, cs.boat};
      const float jx = sc::halton(f % 18 + 1, 2) - 0.5f, jy = sc::halton(f % 18 + 1, 3) - 0.5f;
      sc::render(s, jx, jy, low, c16.data(), m16.data(), z32.data());
      int placed = 0;
      for (const LabSurface& x : lab_read_surfaces()) {
        if (x.width != uint32_t(sc::w) || x.height != uint32_t(sc::h) || x.depth != 1) continue;
        if (x.format == VK_FORMAT_R16G16B16A16_SFLOAT) placed += lab_write_surface(x.key, bytes(c16));
        else if (x.format == VK_FORMAT_R16G16_SFLOAT) placed += lab_write_surface(x.key, bytes(m16));
        else if (x.format == VK_FORMAT_R32_SFLOAT) placed += lab_write_surface(x.key, bytes(z32));
      }
      if (f && placed < 3) return std::printf("only %d of the picture, the motion and the depth have a surface\n", placed), 1;
      double ms = 0;
      for (Captured& c : chain) {
        const uint64_t constants = uint64_t(c.d.user[4]) | uint64_t(c.d.user[5] & 0xFFFF) << 32;
        if (const auto b = g_blocks.find(constants & ~(kBlock - 1)); b != g_blocks.end() && b->second) {
          auto* w = reinterpret_cast<uint32_t*>(constants);
          w[6] = std::bit_cast<uint32_t>(-jx), w[7] = std::bit_cast<uint32_t>(-jy), w[18] = f == 0;
        }
        static uint64_t submission = 0;
        c.d.submission = &c == chain.data() ? ++submission : submission, c.d.list = 0;
        std::string why;
        if (!run_form(c.d, -1, wait_s, nullptr, why)) { std::printf("%7u not run: %s\n", c.d.pso_id, why.substr(0, 200).c_str()), ++bad; continue; }
        if (const double t = lab_gpu_ms(c.d.pso_id); t > 0) ms += t;
      }
      total.push_back(ms);
    }
    std::sort(total.begin(), total.end());
    sc::exact_picture(s, exact);
    const float jx = sc::halton((n - 1) % 18 + 1, 2) - 0.5f, jy = sc::halton((n - 1) % 18 + 1, 3) - 0.5f;
    sc::enlarged(low, jx, jy, plain);
    for (const LabSurface& x : lab_read_surfaces()) {
      if (x.width != uint32_t(sc::W) || x.height != uint32_t(sc::H) || (x.texel_bytes != 4 && x.format != VK_FORMAT_R16G16B16A16_SFLOAT) || x.depth != 1) continue;
      got.assign(size_t(sc::W) * sc::H, {});
      for (size_t i = 0; i < got.size(); ++i) {  // R9G9B9E5 (or halves: how the replay keeps such a surface when compute writes it)
        if (x.texel_bytes == 8) {
          uint16_t c[3];
          std::memcpy(c, x.texels.data() + i * 8, 6);
          got[i] = {sc::from_half(c[0]), sc::from_half(c[1]), sc::from_half(c[2])};
          continue;
        }
        uint32_t v;
        std::memcpy(&v, x.texels.data() + i * 4, 4);
        const float e = std::ldexp(1.0f, int(v >> 27) - 24);
        got[i] = {float(v & 511) * e, float((v >> 9) & 511) * e, float((v >> 18) & 511) * e};
      }
      std::printf("%-18s surface 0x%llx format %d: %.2f dB against the exact picture (a plain enlargement: %.2f dB), %.2f ms\n", cs.name, static_cast<unsigned long long>(x.key), int(x.format),
                  sc::error_db(got, exact), sc::error_db(plain, exact), total[total.size() / 2]);
      if (const char* dump = std::getenv("GDK_LAB_DUMP")) sc::save_ppm(std::format("{}/{}_{:x}.ppm", dump, cs.name, x.key), got);
    }
    std::fflush(stdout);
  }
  return bad;
}
}  // namespace

// (2026-12-24) GDK_LAB_IMAGES=<frame capture folder>: the surfaces a pass reads hold what that frame held, so that a pass which ends early on empty
// input is timed with its real work. Saved pictures (.ppm: 8 bits a channel, float ones with an exposure), .r32 and .rgba16f; a surface without one gets
// the values its writer's line in index.txt lists, in their proportions and in blocks of 8x8 texels. For times, not for comparing results with the game.
void lab_load_images(const std::filesystem::path& dir, uint32_t pso) {
  static std::map<uint64_t, std::vector<std::filesystem::path>> files;
  static std::map<uint64_t, std::vector<std::pair<uint32_t, double>>> shares;
  static bool listed = false;
  if (!std::exchange(listed, true)) {
    std::error_code ec;
    std::vector<std::filesystem::path> all;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) all.push_back(e.path());
    std::sort(all.begin(), all.end());
    for (const auto& p : all)
      if (const std::string n = p.filename().string(); n.find("_0x") != n.npos && p.extension() != ".txt") files[std::strtoull(n.c_str() + n.find("_0x") + 1, nullptr, 16)].push_back(p);
    std::ifstream in(dir / "index.txt");
    for (std::string l; std::getline(in, l);) {
      const size_t w = l.find(" wrote 0x"), v = l.find(" values: ");
      if (w == l.npos || v == l.npos) continue;
      auto& s = shares[std::strtoull(l.c_str() + w + 7, nullptr, 16)];
      s.clear();
      std::istringstream t(l.substr(v + 9));
      for (std::string a, b; t >> a >> b;) s.push_back({uint32_t(std::strtoul(a.c_str(), nullptr, 16)), std::strtod(b.c_str(), nullptr)});
    }
  }
  int pictures = 0, drawn = 0, empty = 0;
  std::string missing;
  const std::string self = std::format("_pso{}_", pso);
  for (LabSurface& x : lab_read_surfaces()) {
    const size_t n = size_t(x.width) * x.height;
    bool done = false;
    if (const auto it = files.find(x.key); it != files.end())
      for (auto p = it->second.rbegin(); p != it->second.rend() && !done; ++p) {
        if (p->filename().string().find(self) != std::string::npos) continue;  // its own result
        const Bytes b = read_file(*p);
        if (p->extension() != ".ppm") {
          if (b.size() != n * x.texel_bytes) continue;
          std::copy(b.begin(), b.end(), x.texels.begin()), done = true;
          continue;
        }
        unsigned w = 0, h = 0;
        if (b.size() < 16 || std::sscanf(reinterpret_cast<const char*>(b.data()), "P6 %u %u", &w, &h) != 2 || w != x.width || h != x.height || b.size() < n * 3) continue;
        const uint8_t* c = b.data() + b.size() - n * 3;
        const auto to_half = [](uint8_t v) { return v ? uint16_t((std::bit_cast<uint32_t>(float(v) / 255.0f) >> 13) - (112u << 10)) : uint16_t(0); };
        for (size_t i = 0; i < n; ++i, c += 3) {
          uint8_t* t = &x.texels[i * x.texel_bytes];
          if (x.format == VK_FORMAT_R16G16B16A16_SFLOAT) {
            const uint16_t q[4] = {to_half(c[0]), to_half(c[1]), to_half(c[2]), 0x3C00};
            std::memcpy(t, q, 8);
          } else if (x.format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
            const uint32_t q = uint32_t(to_half(c[0]) >> 4) | uint32_t(to_half(c[1]) >> 4) << 11 | uint32_t(to_half(c[2]) >> 5) << 22;
            std::memcpy(t, &q, 4);
          } else if (x.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
            const uint32_t q = c[0] * 1023u / 255 | (c[1] * 1023u / 255) << 10 | (c[2] * 1023u / 255) << 20 | 3u << 30;
            std::memcpy(t, &q, 4);
          } else if (x.format == VK_FORMAT_R32_SFLOAT) {
            const float q = float(c[0]) / 255.0f;
            std::memcpy(t, &q, 4);
          } else {
            for (uint32_t k = 0; k < x.texel_bytes; ++k) t[k] = k < 3 ? c[k] : 255;
          }
        }
        done = true;
      }
    if (done) ++pictures;
    else if (const auto s = shares.find(x.key); s != shares.end() && !s->second.empty() && x.texel_bytes <= 16) {
      const uint32_t step = std::min(4u, x.texel_bytes);
      for (uint32_t z = 0; z < x.depth; ++z)
        for (uint32_t y = 0; y < x.height; ++y)
          for (uint32_t i = 0; i < x.width; ++i) {
            uint64_t r = (uint64_t(z) << 40 ^ uint64_t(y / 8) << 20 ^ (i / 8)) * 0x9E3779B97F4A7C15ull;
            r = (r ^ r >> 31) * 0xBF58476D1CE4E5B9ull, r ^= r >> 29;
            double at = double(r % 100000) / 1000.0;
            uint32_t v = s->second.front().first;
            for (const auto& [value, share] : s->second)
              if (v = value, (at -= share) < 0) break;
            uint8_t* t = &x.texels[((size_t(z) * x.height + y) * x.width + i) * x.texel_bytes];
            for (uint32_t k = 0; k + step <= x.texel_bytes; k += step) std::memcpy(t + k, &v, step);
          }
      done = true, ++drawn;
    }
    if (!done) { ++empty; if (missing.size() < 300) missing += std::format(" 0x{:x}({}x{}x{} f{})", x.key, x.width, x.height, x.depth, int(x.format)); }
    else if (!lab_write_surface(x.key, x.texels)) std::printf("        surface 0x%llx was not written\n", static_cast<unsigned long long>(x.key));
  }
  std::printf("%7u images: %d from pictures, %d from value lists, %d as they were:%s\n", pso, pictures, drawn, empty, missing.c_str());
}
#include "hle/d3d12x/tree_lab.inl"
int compute_lab_main(const std::filesystem::path& dir, const std::string& which, int rounds) {
  reserve_low();
  for (auto [n, v] : std::initializer_list<std::pair<const char*, const char*>>{
           {"GDK_HOST", "vulkan"}, {"GDK_COMPUTE_EXEC", "1"}, {"GDK_COMPUTE_IMAGES", "1"}, {"GDK_GPUVA_LAZY", "1"}, {"GDK_GPUVA_MIRROR", "1"},
           {"GDK_REPLAY_SRGB_TARGETS", "1"}, {"GDK_REPLAY_R9G9B9E5", "1"}, {"GDK_MASKED_UNIFORM_WRITES", "1"}, {"GDK_EXEC_SLOW_MS", "0"},
           {"GDK_EXEC_THROTTLE_MS", "0"}, {"GDK_COMPUTE_IMAGES_PARTIAL", "1"}, {"GDK_GPUVA_LAZY_BUDGET_MB", "3072"},
           {"GDK_LEAN_BUILD_MAX", "100000"}})
    set_default(n, v);
  if (!vkhost::init()) return std::puts("no Vulkan device"), 1;
  std::vector<uint32_t> want;
  if (which != "all")
    for (std::istringstream s(which); s;)
      if (std::string x; std::getline(s, x, ',') && !x.empty()) want.push_back(uint32_t(std::strtoul(x.c_str(), nullptr, 10)));
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
    unsigned n = 0, p = 0;
    if (e.path().extension() == ".txt" && std::sscanf(e.path().filename().string().c_str(), "dispatch_%u_pso%u.txt", &n, &p) == 2 &&
        (want.empty() || std::find(want.begin(), want.end(), p) != want.end()))
      files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) return std::printf("no captured dispatches of %s in %s\n", which.c_str(), dir.string().c_str()), 2;
  const double wait_s = [] { const char* v = std::getenv("GDK_LAB_WAIT_S"); return v && *v ? std::strtod(v, nullptr) : 90.0; }();
  std::printf("%7s %15s %6s %6s %9s %9s %11s %10s %9s\n", "pso", "groups", "thr", "instr", "best ms", "median", "us/group", "ns/lane-op", "cpu us");
  int bad = 0;
  if (const char* v = std::getenv("GDK_LAB_FRAMES"); v && *v) {
    std::vector<Captured> chain(files.size());
    for (size_t i = 0; i < files.size(); ++i) {
      std::string why;
      if (!load(files[i], chain[i], why)) return std::printf("%s: %s\n", files[i].filename().string().c_str(), why.c_str()), 1;
      chain[i].d.program = reinterpret_cast<uint64_t>(chain[i].program.data());
    }
    std::printf("%d dispatches a frame\n", int(chain.size()));
    return frames(chain, std::max(2, std::atoi(v)), wait_s);
  }
  std::map<uint32_t, Captured> kept;  // the programs and tables stay alive while the executor may use them
  for (const auto& f : files) {
    Captured c;
    std::string why;
    if (!load(f, c, why)) { std::printf("%s: %s\n", f.filename().string().c_str(), why.c_str()), ++bad; continue; }
    const uint32_t pso = c.d.pso_id;
    Captured& k = kept[pso];
    k = std::move(c);
    k.d.program = reinterpret_cast<uint64_t>(k.program.data());
    if (const char* cmp = std::getenv("GDK_LAB_COMPARE"); cmp && *cmp) { compare(k, std::max(1, std::atoi(cmp)), wait_s); continue; }
    std::vector<double> ms, cpu;  // cpu: what the executor needs to prepare and record the dispatch, in microseconds
    const ULONGLONG start = GetTickCount64();
    std::string last;
    bool imaged = false;
    // (2026-12-27) A dispatch recorded with its surfaces is timed on them: they and the memory it writes are put back before every round, so every round has the same work.
    // Until now only GDK_LAB_COMPARE did so; here the lamps (53110, 53109) ran on black images, in which no lamp reaches anything. GDK_LAB_RECORDED=0: as before.
    static const bool with_recorded = [] { const char* v = std::getenv("GDK_LAB_RECORDED"); return !(v && *v == '0'); }();
    std::map<uint64_t, Bytes> untouched;
    Ranges writes;
    if (with_recorded && !(k.parts.empty() && k.recorded.empty())) {
      lab_set_memory(k.recorded);
      for (const auto& [at, own] : g_blocks) if (own) { const auto* const p = reinterpret_cast<const uint8_t*>(at); if (std::any_of(p, p + kBlock, [](uint8_t x) { return x != 0; })) untouched[at].assign(p, p + kBlock); }
      std::string no;
      for (int warm = 0; warm < 6; ++warm) {  // images it finds at run time are bound two dispatches after they were asked for
        if (!run_form(k.d, -1, wait_s, warm ? nullptr : &writes, no)) break;
        for (const auto& p : k.parts) lab_restore_surface(p.key, p.depth, p.contents);
      }
    }
    const auto again = [&] {
      if (untouched.empty()) return;
      for (const auto& [lo, hi] : writes)
        for (uint64_t at = lo; at < hi;) {
          const uint64_t block = at & ~(kBlock - 1), end = std::min(block + kBlock, hi);
          if (const auto b = g_blocks.find(block); b != g_blocks.end() && b->second) {
            if (const auto u = untouched.find(block); u != untouched.end()) std::memcpy(reinterpret_cast<void*>(at), u->second.data() + (at - block), size_t(end - at));
            else std::memset(reinterpret_cast<void*>(at), 0, size_t(end - at));
          }
          at = end;
        }
      for (const auto& p : k.parts) lab_restore_surface(p.key, p.depth, p.contents);
    };
    // What it left behind, by surface and block; `sorted`: of the words in order of their size, the same for lists that were filled in another order.
    const auto left = [&](std::map<uint64_t, uint64_t>& parts, std::map<uint64_t, uint64_t>& sorted) {
      std::vector<std::pair<uint64_t, Bytes>> memory;
      copy_out(lab_written(), memory);
      const auto take = [&](uint64_t at, const auto& b) {
        std::vector<uint32_t> w(b.size() / 4);
        std::memcpy(w.data(), b.data(), w.size() * 4);
        Bytes all(b.begin(), b.end());
        parts[at] = fnv(all);
        std::sort(w.begin(), w.end());
        std::memcpy(all.data(), w.data(), w.size() * 4);
        sorted[at] = fnv(all);
      };
      for (const auto& [at, b] : memory) take(at, b);
      for (const LabSurface& x : lab_read_surfaces()) take(x.key, x.texels);
    };
    if (!untouched.empty()) {
      const char* v = std::getenv("GDK_LAB_IMAGES");
      if (v && *v && !k.parts.empty()) imaged = true;  // its own surfaces, not those of a picture
      std::map<uint64_t, std::set<uint64_t>> seen, order;
      std::string no, t;
      uint64_t first = 1469598103934665603ull, words = first;
      for (int n = 0; n < 4; ++n) {
        std::map<uint64_t, uint64_t> parts, sorted;
        if (again(), run_form(k.d, -1, wait_s, nullptr, no)) left(parts, sorted);
        for (const auto& [at, h] : sorted) { order[at].insert(h); if (!n) words = (words ^ at ^ h) * 0x100000001b3ull; }
        for (const auto& [at, h] : parts) { seen[at].insert(h); if (!n) first = (first ^ at ^ h) * 0x100000001b3ull; }
      }
      for (const auto& [at, h] : seen) if (h.size() > 1) t += std::format(" 0x{:x} ({} results, sorted {})", at, h.size(), order[at].size());
      std::printf("%7u on its recorded surfaces (%zu); first of four runs left %016llx (its words in order %016llx); not the same in all four:%s\n", pso, k.parts.size(), static_cast<unsigned long long>(first), static_cast<unsigned long long>(words), t.empty() ? " nothing" : t.c_str());
    }
    // GDK_LAB_WIDTHS=1,8,16,32: the program at each of these lane widths, in turn within every round (a table of its own; the usual line is about the last one)
    static const std::vector<uint32_t> widths = [] {
      std::vector<uint32_t> w;
      const char* v = std::getenv("GDK_LAB_WIDTHS");
      for (const char* p = v ? v : ""; *p;) { char* end = nullptr; w.push_back(uint32_t(std::strtoul(p, &end, 10))); p = *end == ',' ? end + 1 : end + std::strlen(end); }
      return w;
    }();
    std::vector<std::vector<double>> by(widths.size());
    for (int r = -2; widths.size() && r < rounds; ++r)  // (two rounds to warm up)
      for (size_t w = 0; w < widths.size(); ++w) {
        lab_width(pso, widths[w]);
        for (;;) {
          again();
          ListTally t;
          dispatch(k.d, t);
          if (t.executed) {
            const auto since = std::chrono::steady_clock::now();
            flush_compute();
            waited(pso, since);
            if (const char* v = std::getenv("GDK_LAB_IMAGES"); v && *v && !std::exchange(imaged, true)) { lab_load_images(v, pso); continue; }
            if (r >= 0) by[w].push_back(lab_gpu_ms(pso));
            break;
          }
          last = lab_last_refusal();
          if ((last.find("compiling") == std::string::npos && last.find("waiting") == std::string::npos && last.find("compile slot") == std::string::npos) || double(GetTickCount64() - start) > wait_s * 1000 * double(widths.size())) { r = rounds, w = widths.size(); break; }
          Sleep(5);
        }
      }
    if (!widths.empty()) {
      std::string row;
      for (size_t w = 0; w < widths.size(); ++w) {
        std::sort(by[w].begin(), by[w].end());
        row += by[w].empty() ? std::format("  {}: -", widths[w]) : std::format("  {}: {:.3f}/{:.3f}", widths[w], by[w].front(), by[w][by[w].size() / 2]);
      }
      std::printf("%7u widths%s  (%u threads a group, %u instructions, %ux%ux%u groups)\n", pso, row.c_str(), k.threads, k.instructions, k.d.groups[0], k.d.groups[1], k.d.groups[2]);
      std::fflush(stdout);
      continue;
    }
    while (int(ms.size()) < std::max(1, rounds)) {
      again();
      ListTally t;
      const auto c0 = std::chrono::steady_clock::now();
      dispatch(k.d, t);
      if (t.executed) {
        cpu.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - c0).count());
        const auto since = std::chrono::steady_clock::now();
        flush_compute();
        waited(pso, since);
        if (const char* v = std::getenv("GDK_LAB_IMAGES"); v && *v && !std::exchange(imaged, true)) { lab_load_images(v, pso); continue; }  // the first run made the surfaces
        ms.push_back(lab_gpu_ms(pso));
        continue;
      }
      last = lab_last_refusal();
      const bool later = last.find("compiling") != std::string::npos || last.find("waiting") != std::string::npos || last.find("compile slot") != std::string::npos;
      if (!later || double(GetTickCount64() - start) > wait_s * 1000) break;
      Sleep(20);
    }
    const std::string groups = std::format("{}x{}x{}", k.d.groups[0], k.d.groups[1], k.d.groups[2]);
    if (ms.empty()) { std::printf("%7u %15s %6u %6u  not run: %s\n", pso, groups.c_str(), k.threads, k.instructions, last.substr(0, 150).c_str()), ++bad; continue; }
    std::sort(ms.begin(), ms.end()), std::sort(cpu.begin(), cpu.end());
    const double n = double(k.d.groups[0]) * k.d.groups[1] * k.d.groups[2];
    std::printf("%7u %15s %6u %6u %9.3f %9.3f %11.3f %10.3f %9.0f  (%u buffers, %u textures)\n", pso, groups.c_str(), k.threads, k.instructions, ms.front(), ms[ms.size() / 2],
                ms.front() * 1000 / n, ms.front() * 1e6 / (n * std::max(1u, k.threads) * std::max(1u, k.instructions)), cpu[cpu.size() / 2], k.buffers, k.textures);
    if (const std::string st = lab_stats(pso); !st.empty()) std::printf("        %s\n", st.c_str());
    if (const char* v = std::getenv("GDK_LAB_HASH"); v && *v == '1') {  // what it wrote, to tell whether two builds of a program do the same
      std::vector<std::pair<uint64_t, Bytes>> memory;
      copy_out(lab_written(), memory);
      std::string h;
      for (const auto& [at, b] : memory) h += std::format(" 0x{:x}+{}:{:08x}", at, b.size(), uint32_t(fnv(b)));
      for (const LabSurface& x : lab_read_surfaces())
        if (static std::map<uint64_t, uint64_t> before; std::exchange(before[x.key], fnv(x.texels)) != before[x.key]) h += std::format(" i{:x}:{:08x}", x.key, uint32_t(before[x.key]));
      std::printf("%7u wrote:%s\n", pso, h.c_str());
    }
    std::fflush(stdout);
  }
  // (2026-12-24, late) GDK_LAB_SET=<n>: n of each dispatch as one piece of work, once with a barrier after every one and once side by side (needs GDK_OVERLAP=1): what
  // the overlap of a frame's costly passes is worth. Milliseconds from the first dispatch recorded to the GPU being done, the best and the middle of the rounds.
  if (const char* v = std::getenv("GDK_LAB_SET"); v && std::atoi(v) > 0) {
    for (const bool ordered : {true, false, true, false}) {
      std::vector<double> ms;
      int left_out = 0;
      for (int r = 0; r < std::max(8, rounds); ++r) {
        const auto t0 = std::chrono::steady_clock::now();
        uint32_t last = 0;
        for (int n = std::atoi(v); n > 0; --n)
          for (auto& [pso, k] : kept) {
            ListTally t;
            k.d.ordered = ordered, last = pso;
            dispatch(k.d, t);
            left_out += t.executed ? 0 : 1;
          }
        flush_compute();
        waited(last, t0);
        ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
      }
      std::sort(ms.begin(), ms.end());
      std::printf("%s: %zu dispatches, best %.2f ms, middle %.2f ms (%d left out)\n", ordered ? "one after another" : "side by side     ", kept.size() * size_t(std::atoi(v)), ms.front(),
                  ms[ms.size() / 2], left_out);
    }
  }
  std::printf("%zu dispatches, %d not run; %llu MiB of title memory, %llu blocks were taken\n", files.size(), bad, static_cast<unsigned long long>(g_committed >> 20),
              static_cast<unsigned long long>(g_taken));
  std::fflush(stdout);
  return bad ? 1 : 0;
}
}  // namespace gdk::hle::d3d12x::replay
