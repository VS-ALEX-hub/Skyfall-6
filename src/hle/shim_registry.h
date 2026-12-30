#pragma once
// Registry of HLE ("high-level emulation") modules and loader interposers.
//
//  * A ShimModule stands in for a console DLL (kernelx.dll, ...). Imports are
//    resolved against its own clean-room exports first, then against the host
//    DLLs listed in `fallback` (kernelx is largely a kernelbase superset).
//  * An interposer replaces a host function by name for every guest import
//    bound to a host or shim module (GetModuleHandleW, GetProcAddress, ...),
//    so guest code sees guest modules as if the OS had loaded them.
//
// Registration happens at static-init time:
//
//   GDK_HLE_REGISTER {
//     r.add_export("kernelx.dll", "XMemAlloc", &kx_XMemAlloc);
//   };

#include "common/win.h"

#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gdk::hle {

struct ShimModule {
  std::string name;  // normalized, e.g. "kernelx.dll"
  std::vector<std::string> fallback;
  std::unordered_map<std::string, void*> exports;
  HMODULE pseudo_handle = nullptr;  // read-only page with minimal PE headers
};

class ShimRegistry {
 public:
  static ShimRegistry& instance();

  ShimModule& module(std::string_view name);
  const ShimModule* find(std::string_view name) const;
  const ShimModule* find_by_handle(HMODULE h) const noexcept;

  void add_export(std::string_view module_name, std::string_view symbol, void* fn);
  void set_fallback(std::string_view module_name, std::vector<std::string> host_dlls);
  void add_interposer(std::string_view symbol, void* fn);
  void* interposer(std::string_view symbol) const;
  size_t interposer_count() const noexcept { return interposers_.size(); }

  template <class F>
  void add_export(std::string_view module_name, std::string_view symbol, F* fn) {
    add_export(module_name, symbol, reinterpret_cast<void*>(fn));
  }
  template <class F>
  void add_interposer(std::string_view symbol, F* fn) {
    add_interposer(symbol, reinterpret_cast<void*>(fn));
  }

 private:
  ShimRegistry() = default;
  std::map<std::string, ShimModule, std::less<>> modules_;
  std::unordered_map<std::string, void*> interposers_;
};

struct Registrar {
  template <class F>
  Registrar(F&& f) {  // NOLINT: implicit by design (GDK_HLE_REGISTER)
    f(ShimRegistry::instance());
  }
};

}  // namespace gdk::hle

#define GDK_HLE_CONCAT_(a, b) a##b
#define GDK_HLE_CONCAT(a, b) GDK_HLE_CONCAT_(a, b)
#define GDK_HLE_REGISTER \
  static const ::gdk::hle::Registrar GDK_HLE_CONCAT(gdk_hle_registrar_, __LINE__) = [](::gdk::hle::ShimRegistry & r)
