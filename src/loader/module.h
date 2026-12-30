#pragma once

#include "loader/pe_image.h"

#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

namespace gdk::loader {

enum class ModuleState { mapped, initializing, initialized, failed };

// A guest PE image mapped by gdkcompat (never registered with ntdll).
struct Module {
  std::string name;  // normalized file name, e.g. "g6.exe", "xcurl.dll"
  std::filesystem::path path;
  uint8_t* base = nullptr;
  size_t size = 0;
  uint64_t preferred_base = 0;
  bool is_main = false;
  bool is_dll = false;

  pe::ImageView view;  // mapped layout
  pe::ExportTable exports;
  pe::TlsInfo tls;
  pe::ExceptionInfo pdata;

  uint32_t entry_rva = 0;
  uint64_t stack_reserve = 0;
  uint64_t stack_commit = 0;

  int tls_index = -1;  // OS TLS index borrowed from a gdktls_N.dll slot
  bool function_table_registered = false;
  std::atomic<bool> thread_calls_disabled{false};  // DisableThreadLibraryCalls

  std::vector<Module*> deps;  // guest modules this one imports from
  std::atomic<ModuleState> state{ModuleState::mapped};

  bool contains(const void* p) const noexcept {
    auto a = static_cast<const uint8_t*>(p);
    return a >= base && a < base + size;
  }
  HMODULE handle() const noexcept { return reinterpret_cast<HMODULE>(base); }
  bool relocated() const noexcept { return reinterpret_cast<uint64_t>(base) != preferred_base; }
  template <class T = void>
  T* at(uint32_t rva) const noexcept {
    return reinterpret_cast<T*>(base + rva);
  }
};

}  // namespace gdk::loader
