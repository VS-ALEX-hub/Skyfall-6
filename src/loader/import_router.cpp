#include "loader/import_router.h"

#include "common/log.h"
#include "common/strings.h"
#include "hle/shim_registry.h"
#include "loader/loader.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <format>

namespace gdk::loader {

// ---- Unresolved-import stubs ------------------------------------------------------

namespace {

struct StubInfo {
  std::string dll;
  std::string symbol;
  bool fatal = false;
  std::atomic<uint64_t> calls{0};
};

}  // namespace

// Entered by `jmp` from a stub thunk, i.e. with the guest's own return address
// and shadow space on the stack. Arguments are lost (rcx carries the StubInfo).
extern "C" uint64_t gdk_unresolved_import(StubInfo* info) {
  uint64_t n = ++info->calls;
  if (info->fatal) {
    log::error("FATAL: unimplemented import {}!{} called", info->dll, info->symbol);
    log::flush();
    if (IsDebuggerPresent()) __debugbreak();
    TerminateProcess(GetCurrentProcess(), 0xC0000139 /* STATUS_ENTRYPOINT_NOT_FOUND */);
  }
  if ((n & (n - 1)) == 0)  // 1st, 2nd, 4th, 8th... call
    log::warn("unimplemented import {}!{} called (call #{}) -> returning 0", info->dll, info->symbol, n);
  return 0;
}

struct ImportRouter::StubArena {
  static constexpr size_t kStubSize = 32;
  static constexpr size_t kChunkSize = 0x10000;

  std::deque<StubInfo> infos;
  uint8_t* chunk = nullptr;
  size_t used = 0;

  void* emit(StubInfo* info) {
    if (!chunk || used + kStubSize > kChunkSize) {
      seal();
      chunk = static_cast<uint8_t*>(VirtualAlloc(nullptr, kChunkSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      if (!chunk) throw std::bad_alloc();
      used = 0;
    }
    uint8_t* p = chunk + used;
    used += kStubSize;
    void* handler = reinterpret_cast<void*>(&gdk_unresolved_import);
    size_t i = 0;
    p[i++] = 0x48; p[i++] = 0xB9;  // mov rcx, imm64 (StubInfo*)
    std::memcpy(p + i, &info, 8); i += 8;
    p[i++] = 0x48; p[i++] = 0xB8;  // mov rax, imm64 (handler)
    std::memcpy(p + i, &handler, 8); i += 8;
    p[i++] = 0xFF; p[i++] = 0xE0;  // jmp rax
    while (i < kStubSize) p[i++] = 0xCC;
    return p;
  }

  // W^X: a chunk is writable only until the import batch that filled it is done.
  void seal() {
    if (!chunk) return;
    DWORD old;
    VirtualProtect(chunk, kChunkSize, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), chunk, kChunkSize);
    chunk = nullptr;
  }
};

// ---- Enum helpers -------------------------------------------------------------------

const char* to_string(Disposition d) noexcept {
  switch (d) {
    case Disposition::automatic: return "auto";
    case Disposition::native: return "native";
    case Disposition::shim: return "shim";
    case Disposition::guest: return "guest";
    case Disposition::stub: return "stub";
  }
  return "?";
}

const char* to_string(Binding b) noexcept {
  switch (b) {
    case Binding::shim: return "shim";
    case Binding::interposer: return "interposed";
    case Binding::native: return "native";
    case Binding::guest: return "guest";
    case Binding::stub: return "stub";
    case Binding::missing: return "missing";
    default: return "?";
  }
}

const char* to_string(UnresolvedPolicy p) noexcept {
  switch (p) {
    case UnresolvedPolicy::stub_log: return "stub_log";
    case UnresolvedPolicy::stub_fatal: return "stub_fatal";
    case UnresolvedPolicy::fail: return "fail";
  }
  return "?";
}

std::optional<Disposition> parse_disposition(std::string_view t) noexcept {
  for (auto d : {Disposition::automatic, Disposition::native, Disposition::shim, Disposition::guest, Disposition::stub})
    if (iequals(t, to_string(d))) return d;
  if (iequals(t, "automatic")) return Disposition::automatic;
  return std::nullopt;
}

std::optional<UnresolvedPolicy> parse_policy(std::string_view t) noexcept {
  for (auto p : {UnresolvedPolicy::stub_log, UnresolvedPolicy::stub_fatal, UnresolvedPolicy::fail})
    if (iequals(t, to_string(p))) return p;
  return std::nullopt;
}

std::string SymbolRef::display() const { return by_ordinal ? std::format("#{}", ordinal) : std::string(name); }

HMODULE ModuleRoute::handle() const noexcept {
  switch (disposition) {
    case Disposition::native: return native;
    case Disposition::shim: return shim ? shim->pseudo_handle : nullptr;
    case Disposition::guest: return guest ? guest->handle() : nullptr;
    default: return nullptr;
  }
}

// ---- Built-in routing table -----------------------------------------------------------

std::vector<RouteRule> ImportRouter::builtin_rules() {
  using D = Disposition;
  auto rule = [](const char* pattern, D d, const char* note, const char* target = "") {
    return RouteRule{pattern, d, target, "builtin", note};
  };
  return {
      // Console kernel surface: clean-room shim, falls back to kernelbase/kernel32/ntdll.
      rule("kernelx.dll", D::shim, "Subsystem 1/2: console kernel (memory, threads, files)"),
      // Console graphics runtime: translated to PC D3D12 FL 12_1 by Subsystem 3.
      rule("d3d12_x.dll", D::stub, "Subsystem 3: console D3D12 (Xbox One)"),
      rule("d3d12_xs.dll", D::shim, "Subsystem 3: console D3D12 (Series X|S), src/hle/d3d12x"),
      rule("d3d11_x.dll", D::stub, "Subsystem 3: console D3D11"),
      rule("xg_xs.dll", D::shim, "Subsystem 3: console texture layout library, src/hle/xg"),
      rule("xg_x*.dll", D::stub, "Subsystem 3: console texture/tiling library"),
      rule("xg_xs*.dll", D::stub, "Subsystem 3: console texture/tiling library"),
      // Platform runtime services.
      rule("xmem*.dll", D::shim, "Subsystem 2: console title memory allocator (src/hle/xmem)"),
      rule("xgameruntime*.dll", D::native, "Subsystem 4: GDK XGameRuntime (the PC Gaming Runtime in System32)"),
      rule("acphal.dll", D::shim, "Subsystem 4: console audio hardware HAL (src/hle/acphal: no coprocessor on this host)"),
      rule("xapu.dll", D::shim, "Subsystem 4: console audio processing (src/hle/acphal/audio_trace.cpp: logging stubs, return 0)"),
      rule("xcrdapi.dll", D::shim, "Subsystem 4: console DirectStorage runtime (src/hle/xcrdapi)"),
      rule("chad.dll", D::shim, "Subsystem 4: console audio DSP (XDsp*; src/hle/acphal/audio_trace.cpp: logging stubs, return 0)"),
      rule("xaudio2_9*.dll", D::native, "host XAudio2 (Subsystem 4 may shim)"),
      rule("gameinput.dll", D::automatic, "host GameInput redistributable if installed (Subsystem 4)"),
      // Universal CRT is ABI-stable between console and PC: use the host's.
      rule("ucrtbase.dll", D::native, "host Universal CRT"),
      rule("api-ms-win-crt-*", D::native, "host Universal CRT API sets"),
      // Everything else under api-ms-win-*: host API sets where they exist, stubs otherwise.
      rule("api-ms-win-*", D::automatic, "host API set"),
      rule("ext-ms-win-*", D::automatic, "host extension API set"),
  };
}

// ---- Router -------------------------------------------------------------------------

ImportRouter::ImportRouter(Loader& loader, UnresolvedPolicy policy)
    : loader_(loader), policy_(policy), rules_(builtin_rules()), stubs_(std::make_unique<StubArena>()) {}

ImportRouter::~ImportRouter() = default;

void ImportRouter::set_config_rules(std::vector<RouteRule> rules) {
  std::lock_guard lock(mutex_);
  rules.insert(rules.end(), std::make_move_iterator(rules_.begin()), std::make_move_iterator(rules_.end()));
  rules_ = std::move(rules);
}

const RouteRule* ImportRouter::match(std::string_view normalized) const {
  for (const auto& r : rules_)
    if (glob_match(r.pattern, normalized)) return &r;
  return nullptr;
}

namespace {
HMODULE load_host_dll(const std::string& name) {
  // Never from the game directory: console builds of system DLLs live there.
  return LoadLibraryExW(to_wide(name).c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}
}  // namespace

ModuleRoute& ImportRouter::route(std::string_view dll) {
  std::lock_guard lock(mutex_);
  std::string key = normalize_dll_name(dll);
  if (auto it = routes_.find(key); it != routes_.end()) return it->second;

  ModuleRoute r;
  r.import_name = key;
  const RouteRule* rule = match(key);
  Disposition d = rule ? rule->disposition : Disposition::automatic;
  r.target = (rule && !rule->target.empty()) ? normalize_dll_name(rule->target) : key;
  r.reason = rule ? std::format("{} rule '{}'", rule->origin, rule->pattern) : "no rule";

  if (d == Disposition::automatic) {
    if (loader_.find_guest_file(r.target)) {
      d = Disposition::guest;
      r.reason += ", found in game directory";
    } else if (hle::ShimRegistry::instance().find(r.target)) {
      d = Disposition::shim;
      r.reason += ", HLE module registered";
    } else {
      d = Disposition::native;
      r.reason += ", host DLL";
    }
  }

  switch (d) {
    case Disposition::guest: {
      auto path = loader_.find_guest_file(r.target);
      if (!path) {
        log::warn("route {}: guest DLL '{}' not found in search paths -> stub", key, r.target);
        d = Disposition::stub;
        r.reason += ", guest file missing";
        break;
      }
      try {
        r.guest = loader_.load_module(*path);
      } catch (const std::exception& e) {
        log::error("route {}: failed to map guest DLL '{}': {} -> stub", key, path->string(), e.what());
        d = Disposition::stub;
        r.reason += ", guest map failed";
      }
      break;
    }
    case Disposition::shim: {
      r.shim = hle::ShimRegistry::instance().find(r.target);
      if (!r.shim) {
        log::warn("route {}: no HLE module named '{}' -> stub", key, r.target);
        d = Disposition::stub;
        break;
      }
      for (const auto& fb : r.shim->fallback)
        if (HMODULE h = load_host_dll(fb)) r.fallbacks.push_back(h);
      break;
    }
    case Disposition::native:
      r.native = load_host_dll(r.target);
      if (!r.native) {
        log::debug("route {}: '{}' not available on this host (error {}) -> stub", key, r.target, GetLastError());
        d = Disposition::stub;
        r.reason += ", not present on host";
      }
      break;
    default:
      break;
  }
  r.disposition = d;
  log::debug("route {} => {}{} ({})", key, to_string(d), r.target != key ? ":" + r.target : "", r.reason);
  // A cyclic guest import may have inserted this key while we were mapping.
  return routes_.try_emplace(key, std::move(r)).first->second;
}

Resolution ImportRouter::resolve(ModuleRoute& r, const SymbolRef& sym, bool allow_stub) {
  auto& registry = hle::ShimRegistry::instance();
  const std::string name_z(sym.name);  // GetProcAddress needs a terminated string
  auto native_lookup = [&](HMODULE h) -> void* {
    if (!h) return nullptr;
    LPCSTR name = sym.by_ordinal ? MAKEINTRESOURCEA(sym.ordinal) : name_z.c_str();
    return reinterpret_cast<void*>(GetProcAddress(h, name));
  };

  switch (r.disposition) {
    case Disposition::shim:
      if (!sym.by_ordinal) {
        if (void* p = registry.interposer(sym.name)) return {p, Binding::interposer};
        auto it = r.shim->exports.find(std::string(sym.name));
        if (it != r.shim->exports.end()) return {it->second, Binding::shim};
        for (HMODULE fb : r.fallbacks)
          if (void* p = native_lookup(fb)) return {p, Binding::native};
      }
      break;
    case Disposition::native:
      if (!sym.by_ordinal)
        if (void* p = registry.interposer(sym.name)) return {p, Binding::interposer};
      // Ordinal imports with a known name (the title imports GameInput.dll by ordinal 1, which is
      // GameInputCreate in the console's and the host's export tables): interposed by that name.
      // Bink2Scarlett.dll imports XAudio2_9.dll by ordinal 1 (XAudio2Create) the same way.
      if (sym.by_ordinal && sym.ordinal == 1 && r.import_name == "gameinput.dll")
        if (void* p = registry.interposer("GameInputCreate")) return {p, Binding::interposer};
      if (sym.by_ordinal && sym.ordinal == 1 && r.import_name == "xaudio2_9.dll")
        if (void* p = registry.interposer("XAudio2Create")) return {p, Binding::interposer};
      // ws2_32.dll by ordinal (the title imports Winsock this way): Winsock's stable ordinals for the
      // calls the network isolation interposes (2026-12-08).
      if (sym.by_ordinal && r.import_name == "ws2_32.dll") {
        const char* name = sym.ordinal == 2 ? "bind" : sym.ordinal == 4 ? "connect" : sym.ordinal == 20 ? "sendto" : sym.ordinal == 52 ? "gethostbyname" : nullptr;
        if (name)
          if (void* p = registry.interposer(name)) return {p, Binding::interposer};
      }
      if (void* p = native_lookup(r.native)) return {p, Binding::native};
      break;
    case Disposition::guest:
      if (r.guest) {
        Resolution res = loader_.resolve_export(*r.guest, sym);
        if (res.address) return res;
      }
      break;
    default:
      break;
  }
  if (!allow_stub) return {};
  return {make_stub(r.import_name, sym.display()), Binding::stub};
}

void* ImportRouter::make_stub(std::string_view dll, std::string_view symbol) {
  std::lock_guard lock(mutex_);
  StubInfo& info = stubs_->infos.emplace_back();
  info.dll = std::string(dll);
  info.symbol = std::string(symbol);
  info.fatal = policy_ == UnresolvedPolicy::stub_fatal;
  return stubs_->emit(&info);
}

void ImportRouter::bind_imports(Module& m) {
  std::lock_guard lock(mutex_);
  auto imports = pe::parse_imports(m.view);
  for (const auto& im : imports) {
    ModuleRoute& r = route(im.dll);
    if (r.guest && r.guest != &m && std::find(m.deps.begin(), m.deps.end(), r.guest) == m.deps.end())
      m.deps.push_back(r.guest);

    Stats st;
    st.importer = m.name;
    st.dll = normalize_dll_name(im.dll) + (im.delay ? " (delay)" : "");
    st.route = r.target == r.import_name ? to_string(r.disposition)
                                         : std::format("{}:{}", to_string(r.disposition), r.target);
    for (const auto& s : im.symbols) {
      SymbolRef ref{s.name, s.ordinal, s.by_ordinal};
      Resolution res = resolve(r, ref, policy_ != UnresolvedPolicy::fail);
      if (!res.address)
        throw LoaderError(std::format("{}: unresolved import {}!{} (unresolved = fail)", m.name, im.dll, ref.display()));
      if (size_t(s.iat_rva) + sizeof(void*) > m.size)
        throw LoaderError(std::format("{}: IAT slot for {}!{} outside image", m.name, im.dll, ref.display()));
      *m.at<void*>(s.iat_rva) = res.address;
      ++st.counts[size_t(res.binding)];
      if (res.binding == Binding::stub) st.stubbed.push_back(ref.display());
    }
    if (im.delay && im.module_handle_rva && size_t(im.module_handle_rva) + sizeof(HMODULE) <= m.size)
      *m.at<HMODULE>(im.module_handle_rva) = r.handle();
    stats_.push_back(std::move(st));
  }
  stubs_->seal();
}

size_t ImportRouter::total_stubs() const {
  std::lock_guard lock(mutex_);
  size_t n = 0;
  for (const auto& s : stats_) n += s.counts[size_t(Binding::stub)];
  return n;
}

void ImportRouter::write_report(std::ostream& out, const std::vector<std::string>& module_order) const {
  std::lock_guard lock(mutex_);
  // Stats are recorded in binding (recursion) order; group them per importer.
  std::vector<const Stats*> sorted;
  for (const auto& s : stats_) sorted.push_back(&s);
  auto rank = [&](const std::string& name) {
    auto it = std::find(module_order.begin(), module_order.end(), name);
    return size_t(it - module_order.begin());
  };
  std::stable_sort(sorted.begin(), sorted.end(),
                   [&](const Stats* a, const Stats* b) { return rank(a->importer) < rank(b->importer); });

  std::string current;
  for (const Stats* sp : sorted) {
    const Stats& s = *sp;
    if (s.importer != current) {
      current = s.importer;
      out << std::format("\n{} imports\n", current);
      out << std::format("  {:<52} {:<10} {:>6} {:>6} {:>6} {:>6} {:>6} {:>6}\n", "dll", "route", "total", "shim",
                         "intrp", "native", "guest", "stub");
    }
    uint32_t total = 0;
    for (auto c : s.counts) total += c;
    out << std::format("  {:<52} {:<10} {:>6} {:>6} {:>6} {:>6} {:>6} {:>6}\n", s.dll, s.route, total,
                       s.counts[size_t(Binding::shim)], s.counts[size_t(Binding::interposer)],
                       s.counts[size_t(Binding::native)], s.counts[size_t(Binding::guest)],
                       s.counts[size_t(Binding::stub)]);
    if (!s.stubbed.empty()) {
      std::string line = "      stubbed:";
      for (const auto& name : s.stubbed) {
        if (line.size() + name.size() > 118) {
          out << line << '\n';
          line = "             ";
        }
        line += ' ';
        line += name;
      }
      out << line << '\n';
    }
  }
}

}  // namespace gdk::loader
