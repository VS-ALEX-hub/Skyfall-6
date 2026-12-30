#pragma once
// Static (implicit) TLS for manually mapped images.
//
// Compiled guest code reads thread-local data as
//     gs:[0x58] (TEB.ThreadLocalStoragePointer) [ _tls_index ] + offset
// and only ntdll can hand out _tls_index values and manage that per-thread
// array. So indices are borrowed from the OS: each guest module with a TLS
// directory gets its own copy of the CRT-free gdktls_N.dll, loaded normally.
// ntdll assigns it an index and allocates a GDK_TLS_SLOT_BYTES block for every
// current and future thread (the slot's TLS directory declares that much
// zero-fill). The guest's _tls_index is set to the slot's index and the guest
// template is copied into the slot's block on every thread.
//
// The block pointers themselves are never replaced: on Windows 10/11 ntdll's
// TLS blocks carry a hidden 16-byte header, so a foreign heap pointer in the
// TLS array corrupts the heap when ntdll frees it at thread exit.
//
// gdktls_0.dll is a zero-capacity notifier: its DLL_THREAD_ATTACH/DETACH drive
// template copies, guest TLS callbacks and guest DllMain thread notifications.

#include "common/win.h"

#include <filesystem>
#include <vector>

namespace gdk::loader {

class Loader;
struct Module;

class TlsManager {
 public:
  TlsManager(Loader& loader, std::filesystem::path slot_dir, int slot_count);
  ~TlsManager();

  void start();            // loads the notifier slot
  void attach(Module& m);  // no-op unless m has a TLS directory

 private:
  struct Slot {
    HMODULE dll = nullptr;
    ULONG index = 0;
    size_t capacity = 0;
    Module* owner = nullptr;
  };

  static void WINAPI on_slot_event(void* ctx, DWORD reason);
  void thread_attach() noexcept;
  void thread_detach() noexcept;
  static void fill_block(const Slot& s, void* block) noexcept;
  void fill_on_other_threads(const Slot& s);
  HMODULE load_slot(int n, Slot& out);

  Loader& loader_;
  std::filesystem::path dir_;
  int count_;
  int next_ = 1;
  bool exe_slot_taken_ = false;  // index 0 given to the main exe (under gdkhost.exe)
  HMODULE notifier_ = nullptr;
  mutable SRWLOCK lock_ = SRWLOCK_INIT;
  std::vector<Slot> slots_;
};

}  // namespace gdk::loader
