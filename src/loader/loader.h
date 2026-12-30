#pragma once
// Subsystem 1 orchestrator: maps guest PE images (exe + DLLs found in the game
// directory), applies relocations, binds imports through the ImportRouter,
// wires static TLS and unwind tables, then runs DllMain / the entry point.
//
// Guest modules are invisible to ntdll's loader. Everything that would
// normally consult the PEB module list (GetModuleHandle, GetProcAddress,
// RtlPcToFileHeader, ...) is answered by interposers in
// src/hle/loader_interposers.cpp that ask this class first.

#include "loader/import_router.h"
#include "loader/module.h"
#include "loader/tls.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <vector>

namespace gdk::loader {

class LoaderError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct LoaderOptions {
  std::filesystem::path main_executable;
  std::vector<std::filesystem::path> search_paths;
  UnresolvedPolicy unresolved = UnresolvedPolicy::stub_log;
  std::vector<RouteRule> routes;  // from config; precede the built-in table
  bool force_relocate = false;
  std::filesystem::path tls_slot_dir;  // where gdktls_N.dll live
  int tls_slot_count = 8;
};

class Loader {
 public:
  explicit Loader(LoaderOptions options);
  ~Loader();
  Loader(const Loader&) = delete;
  Loader& operator=(const Loader&) = delete;

  static Loader* active() noexcept;

  Module& load_main();
  // Maps + binds (no initialization). Returns the existing module if already loaded.
  Module* load_module(const std::filesystem::path& path, bool is_main = false);
  // Runs TLS callbacks and DllMain(PROCESS_ATTACH), dependencies first.
  void initialize(Module& m);
  // Creates the guest main thread (with the image's stack reserve), initializes
  // all modules on it and calls the entry point. Returns the thread's exit code.
  int run_main();
  // DLL_PROCESS_DETACH in reverse initialization order (from the ExitProcess interposer).
  void shutdown(unsigned exit_code) noexcept;
  // DLL_THREAD_ATTACH / DETACH broadcast (from TlsManager's notifier slot).
  void notify_thread(DWORD reason) noexcept;

  std::optional<std::filesystem::path> find_guest_file(std::string_view dll) const;
  Module* find_by_name(std::string_view normalized_name) const;
  Module* find_by_address(const void* p) const noexcept;
  Module* find_by_handle(HMODULE h) const noexcept;
  Module* main_module() const noexcept { return main_; }
  std::vector<Module*> modules() const;

  // Export lookup inside a guest module, following forwarders through the router.
  Resolution resolve_export(Module& m, const SymbolRef& sym, int depth = 0);

  ImportRouter& router() noexcept { return *router_; }
  TlsManager& tls() noexcept { return *tls_; }
  const LoaderOptions& options() const noexcept { return options_; }

  void write_report(std::ostream& out) const;
  std::string describe_address(const void* p) const;

 private:
  Module& map_image(const std::filesystem::path& path, bool is_main);
  void relocate(Module& m, int64_t delta);
  void init_security_cookie(Module& m);
  void register_function_table(Module& m);
  void apply_protections(Module& m);
  void run_tls_callbacks(Module& m, DWORD reason) noexcept;
  bool call_dll_main(Module& m, DWORD reason, void* reserved) noexcept;

  LoaderOptions options_;
  std::unique_ptr<ImportRouter> router_;
  std::unique_ptr<TlsManager> tls_;

  std::recursive_mutex load_mutex_;  // serializes mapping/binding/init (the "loader lock")
  mutable SRWLOCK list_lock_ = SRWLOCK_INIT;  // guards modules_ / init_order_ for lookups
  std::vector<std::unique_ptr<Module>> modules_;
  std::vector<Module*> init_order_;
  Module* main_ = nullptr;
  std::atomic<bool> shutting_down_{false};
};

}  // namespace gdk::loader
