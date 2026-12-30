#include "hle/shim_registry.h"

#include "common/strings.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace gdk::hle {
namespace {

// Some titles walk the headers of whatever GetModuleHandle returns, so shim
// handles point at a page holding a minimal, export-less PE header.
HMODULE make_pseudo_handle(std::string_view name) {
  auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  if (!page) throw std::bad_alloc();
  auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(page);
  dos->e_magic = IMAGE_DOS_SIGNATURE;
  dos->e_lfanew = 0x40;
  auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(page + 0x40);
  nt->Signature = IMAGE_NT_SIGNATURE;
  nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
  nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
  nt->FileHeader.Characteristics = IMAGE_FILE_DLL | IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_LARGE_ADDRESS_AWARE;
  auto& o = nt->OptionalHeader;
  o.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
  o.ImageBase = reinterpret_cast<ULONGLONG>(page);
  o.SectionAlignment = 0x1000;
  o.FileAlignment = 0x200;
  o.SizeOfImage = 0x1000;
  o.SizeOfHeaders = 0x1000;
  o.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_GUI;
  o.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
  std::memcpy(page + 0x800, name.data(), std::min<size_t>(name.size(), 0x7FF));  // aids debugging
  DWORD old;
  VirtualProtect(page, 0x1000, PAGE_READONLY, &old);
  return reinterpret_cast<HMODULE>(page);
}

}  // namespace

ShimRegistry& ShimRegistry::instance() {
  static ShimRegistry registry;
  return registry;
}

ShimModule& ShimRegistry::module(std::string_view name) {
  std::string key = normalize_dll_name(name);
  auto it = modules_.find(key);
  if (it == modules_.end()) {
    ShimModule m;
    m.name = key;
    m.pseudo_handle = make_pseudo_handle(key);
    it = modules_.emplace(key, std::move(m)).first;
  }
  return it->second;
}

const ShimModule* ShimRegistry::find(std::string_view name) const {
  auto it = modules_.find(normalize_dll_name(name));
  return it == modules_.end() ? nullptr : &it->second;
}

const ShimModule* ShimRegistry::find_by_handle(HMODULE h) const noexcept {
  if (!h) return nullptr;
  for (const auto& [_, m] : modules_)
    if (m.pseudo_handle == h) return &m;
  return nullptr;
}

void ShimRegistry::add_export(std::string_view module_name, std::string_view symbol, void* fn) {
  module(module_name).exports[std::string(symbol)] = fn;
}

void ShimRegistry::set_fallback(std::string_view module_name, std::vector<std::string> host_dlls) {
  module(module_name).fallback = std::move(host_dlls);
}

void ShimRegistry::add_interposer(std::string_view symbol, void* fn) { interposers_[std::string(symbol)] = fn; }

void* ShimRegistry::interposer(std::string_view symbol) const {
  auto it = interposers_.find(std::string(symbol));
  return it == interposers_.end() ? nullptr : it->second;
}

}  // namespace gdk::hle
