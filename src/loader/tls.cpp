#include "loader/tls.h"

#include "common/log.h"
#include "loader/loader.h"
#include "loader/module.h"

#include <intrin.h>
#include <tlhelp32.h>

#include <cstring>
#include <format>

namespace gdk::loader {
namespace {

using GetIndexFn = ULONG(WINAPI*)(void);
using CapacityFn = SIZE_T(WINAPI*)(void);
using SetCallbackFn = void(WINAPI*)(void(WINAPI*)(void*, DWORD), void*);

constexpr size_t kTebTlsPointer = 0x58;  // TEB.ThreadLocalStoragePointer (x64)

struct ThreadBasicInformation {
  LONG ExitStatus;
  PVOID TebBaseAddress;
  struct {
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
  } ClientId;
  ULONG_PTR AffinityMask;
  LONG Priority;
  LONG BasePriority;
};
using NtQueryInformationThreadFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);

void** current_tls_array() noexcept { return reinterpret_cast<void**>(__readgsqword(kTebTlsPointer)); }

void* query_teb(HANDLE thread) noexcept {
  static auto fn = reinterpret_cast<NtQueryInformationThreadFn>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
  if (!fn) return nullptr;
  ThreadBasicInformation tbi{};
  if (fn(thread, 0 /* ThreadBasicInformation */, &tbi, sizeof tbi, nullptr) < 0) return nullptr;
  return tbi.TebBaseAddress;
}

}  // namespace

TlsManager::TlsManager(Loader& loader, std::filesystem::path slot_dir, int slot_count)
    : loader_(loader), dir_(std::move(slot_dir)), count_(slot_count) {}

TlsManager::~TlsManager() {
  // Slot DLLs stay loaded for the life of the process (ntdll owns the blocks);
  // just stop forwarding notifications to a dead object.
  if (notifier_)
    if (auto set = reinterpret_cast<SetCallbackFn>(GetProcAddress(notifier_, "GdkTlsSlot_SetCallback")))
      set(nullptr, nullptr);
}

HMODULE TlsManager::load_slot(int n, Slot& out) {
  auto path = dir_ / std::format(L"gdktls_{}.dll", n);
  HMODULE h = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!h) throw LoaderError(std::format("cannot load TLS slot '{}' (error {})", path.string(), GetLastError()));
  auto get = reinterpret_cast<GetIndexFn>(GetProcAddress(h, "GdkTlsSlot_GetIndex"));
  auto cap = reinterpret_cast<CapacityFn>(GetProcAddress(h, "GdkTlsSlot_Capacity"));
  if (!get || !cap) throw LoaderError(std::format("'{}' is not a gdktls slot DLL", path.string()));
  out.dll = h;
  out.index = get();
  out.capacity = cap();
  void** arr = current_tls_array();
  if (!arr || !arr[out.index]) throw LoaderError(std::format("'{}' received no TLS block from the OS loader", path.string()));
  return h;
}

void TlsManager::start() {
  Slot s;
  notifier_ = load_slot(0, s);
  auto set = reinterpret_cast<SetCallbackFn>(GetProcAddress(notifier_, "GdkTlsSlot_SetCallback"));
  if (!set) throw LoaderError("gdktls_0.dll lacks GdkTlsSlot_SetCallback");
  set(&TlsManager::on_slot_event, this);
  log::debug("tls: notifier slot loaded (os index {})", s.index);
}

void TlsManager::attach(Module& m) {
  if (!m.tls.present) return;
  if (next_ >= count_)
    throw LoaderError(std::format("{}: out of TLS slots ({} in use; rebuild with a larger GDK_TLS_SLOTS)", m.name, count_ - 1));
  if (m.tls.alignment > 16)
    log::warn("{}: TLS requests {}-byte alignment; OS TLS blocks are 16-byte aligned", m.name, m.tls.alignment);

  Slot s;
  // The title exe hardwires index 0 (gs:[0x58][0]). Under gdkhost.exe index 0 is the host's
  // reserve, so the exe takes it; otherwise (gdkcompat.exe --in-process / --dry-run) it
  // borrows a slot like a DLL, and those direct index-0 reads would hit the host's block.
  using HostIndexFn = ULONG(WINAPI*)(void);
  using HostCapFn = SIZE_T(WINAPI*)(void);
  HMODULE self = GetModuleHandleW(nullptr);
  auto host_index = reinterpret_cast<HostIndexFn>(GetProcAddress(self, "GdkHost_TlsIndex"));
  auto host_cap = reinterpret_cast<HostCapFn>(GetProcAddress(self, "GdkHost_TlsCapacity"));
  if (m.is_main && host_index && host_cap && !exe_slot_taken_) {
    s.index = host_index();
    s.capacity = host_cap();
    if (s.index != 0) throw LoaderError(std::format("gdkhost.exe got TLS index {} instead of 0", s.index));
    void** arr = current_tls_array();
    if (!arr || !arr[0]) throw LoaderError("gdkhost.exe has no TLS block for index 0");
    exe_slot_taken_ = true;
    log::info("tls: {} takes index 0 (the host exe's {}-byte reserve)", m.name, s.capacity);
  } else {
    if (m.is_main) log::warn("tls: {} borrows a slot: its direct gs:[0x58][0] reads will not see its TLS (run through gdkhost.exe)", m.name);
    load_slot(next_++, s);
  }
  s.owner = &m;
  const size_t need = size_t(m.tls.template_size) + m.tls.zero_fill;
  if (need > s.capacity)
    throw LoaderError(std::format("{}: needs {} bytes of TLS but slots hold {} (rebuild with a larger GDK_TLS_SLOT_BYTES)",
                                  m.name, need, s.capacity));
  AcquireSRWLockShared(&lock_);
  for (const Slot& other : slots_)
    if (other.index == s.index) {
      ReleaseSRWLockShared(&lock_);
      throw LoaderError(std::format("{}: OS reused TLS index {}", m.name, s.index));
    }
  ReleaseSRWLockShared(&lock_);

  m.tls_index = int(s.index);
  if (m.tls.index_rva) {
    if (size_t(m.tls.index_rva) + sizeof(ULONG) > m.size) throw LoaderError(std::format("{}: _tls_index outside image", m.name));
    *m.at<ULONG>(m.tls.index_rva) = s.index;
  }

  fill_block(s, current_tls_array()[s.index]);
  fill_on_other_threads(s);

  // Publish last: from here on the notifier fills this slot on new threads.
  AcquireSRWLockExclusive(&lock_);
  slots_.push_back(s);
  ReleaseSRWLockExclusive(&lock_);
  log::info("tls: {} -> os index {} ({} + {} bytes of {}, {} callback(s))", m.name, s.index, m.tls.template_size,
            m.tls.zero_fill, s.capacity, m.tls.callback_rvas.size());
}

void TlsManager::fill_block(const Slot& s, void* block) noexcept {
  if (!block) return;
  auto* b = static_cast<uint8_t*>(block);
  const Module& m = *s.owner;
  std::memcpy(b, m.base + m.tls.template_rva, m.tls.template_size);
  std::memset(b + m.tls.template_size, 0, s.capacity - m.tls.template_size);
}

void TlsManager::fill_on_other_threads(const Slot& s) {
  const DWORD pid = GetCurrentProcessId();
  const DWORD self = GetCurrentThreadId();
  std::vector<DWORD> tids;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return;
  THREADENTRY32 te{};
  te.dwSize = sizeof te;
  for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
    if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) tids.push_back(te.th32ThreadID);
  CloseHandle(snap);

  int filled = 0;
  for (DWORD tid : tids) {
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!h) continue;
    if (SuspendThread(h) != DWORD(-1)) {
      if (void* teb = query_teb(h))
        if (void** arr = *reinterpret_cast<void***>(static_cast<uint8_t*>(teb) + kTebTlsPointer)) {
          fill_block(s, arr[s.index]);
          ++filled;
        }
      ResumeThread(h);
    }
    CloseHandle(h);
  }
  if (filled) log::debug("tls: initialized {} block on {} pre-existing thread(s)", s.owner->name, filled);
}

void WINAPI TlsManager::on_slot_event(void* ctx, DWORD reason) {
  auto* self = static_cast<TlsManager*>(ctx);
  if (reason == DLL_THREAD_ATTACH) self->thread_attach();
  else if (reason == DLL_THREAD_DETACH) self->thread_detach();
}

void TlsManager::thread_attach() noexcept {
  // Runs under the OS loader lock, after ntdll allocated this thread's blocks.
  if (void** arr = current_tls_array()) {
    AcquireSRWLockShared(&lock_);
    for (const Slot& s : slots_) fill_block(s, arr[s.index]);
    ReleaseSRWLockShared(&lock_);
  }
  loader_.notify_thread(DLL_THREAD_ATTACH);
}

void TlsManager::thread_detach() noexcept {
  // ntdll frees the blocks after every DllMain has run.
  loader_.notify_thread(DLL_THREAD_DETACH);
}

}  // namespace gdk::loader
