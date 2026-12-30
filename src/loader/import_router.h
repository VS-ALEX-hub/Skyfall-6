#pragma once
// Import routing: decides, per imported DLL, where its symbols come from.
//
//   rule lookup (config [routes] first, then builtin_rules())
//     -> Disposition: native | shim | guest | stub | automatic
//   per symbol:
//     interposer (loader-aware override)  -- native & shim routes only
//     shim export                          -- shim routes
//     shim fallback host DLLs              -- e.g. kernelx -> kernelbase
//     host GetProcAddress                  -- native routes
//     guest export table (+ forwarders)    -- guest routes
//     logging stub                         -- per UnresolvedPolicy
//
// Delay-load imports are bound eagerly, so the guest's __delayLoadHelper2 never
// runs against a module ntdll does not know about.

#include "common/win.h"
#include "loader/pe_image.h"

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace gdk::hle {
struct ShimModule;
}

namespace gdk::loader {

class Loader;
struct Module;

enum class Disposition { automatic, native, shim, guest, stub };
enum class UnresolvedPolicy { stub_log, stub_fatal, fail };
enum class Binding : int { shim, interposer, native, guest, stub, missing, count_ };

const char* to_string(Disposition d) noexcept;
const char* to_string(Binding b) noexcept;
const char* to_string(UnresolvedPolicy p) noexcept;
std::optional<Disposition> parse_disposition(std::string_view text) noexcept;
std::optional<UnresolvedPolicy> parse_policy(std::string_view text) noexcept;

struct RouteRule {
  std::string pattern;  // glob over the normalized DLL name
  Disposition disposition = Disposition::automatic;
  std::string target;  // optional replacement DLL / shim name
  std::string origin;  // "builtin" or "config:<file>"
  std::string note;
};

struct SymbolRef {
  std::string_view name;
  uint16_t ordinal = 0;
  bool by_ordinal = false;
  std::string display() const;
};

struct Resolution {
  void* address = nullptr;
  Binding binding = Binding::missing;
};

struct ModuleRoute {
  std::string import_name;  // normalized
  Disposition disposition = Disposition::stub;
  std::string target;
  std::string reason;
  HMODULE native = nullptr;
  const hle::ShimModule* shim = nullptr;
  Module* guest = nullptr;
  std::vector<HMODULE> fallbacks;
  HMODULE handle() const noexcept;  // what the delay-load HMODULE cell receives
};

class ImportRouter {
 public:
  ImportRouter(Loader& loader, UnresolvedPolicy policy);
  ~ImportRouter();

  static std::vector<RouteRule> builtin_rules();
  void set_config_rules(std::vector<RouteRule> rules);

  // Cached per DLL. May map guest DLLs (recursing into the loader).
  ModuleRoute& route(std::string_view dll);
  Resolution resolve(ModuleRoute& route, const SymbolRef& sym, bool allow_stub);
  // Walks the module's import + delay-import tables and fills its IAT.
  void bind_imports(Module& m);

  void write_report(std::ostream& out, const std::vector<std::string>& module_order) const;
  size_t total_stubs() const;

 private:
  struct Stats {
    std::string importer;
    std::string dll;
    std::string route;
    std::array<uint32_t, size_t(Binding::count_)> counts{};
    std::vector<std::string> stubbed;
  };
  struct StubArena;

  const RouteRule* match(std::string_view normalized) const;
  void* make_stub(std::string_view dll, std::string_view symbol);

  Loader& loader_;
  UnresolvedPolicy policy_;
  std::vector<RouteRule> rules_;
  mutable std::recursive_mutex mutex_;
  std::map<std::string, ModuleRoute, std::less<>> routes_;
  std::vector<Stats> stats_;
  std::unique_ptr<StubArena> stubs_;
};

}  // namespace gdk::loader
