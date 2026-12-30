// (2026-12-24) GDK_HEAP_GUARD=1 (diagnosis): every block of this module's operator new gets a head with the stack that made it and 16 known bytes behind its
// end. Both are looked at when it is freed and by a sweep every three seconds; a freed block is kept for a while, filled with 0xDD, and looked at again before
// its memory goes back. exec290 ended after 445 s with 0xC0000374: Windows notices a damaged heap at some later malloc, and says nothing about who did it.
// Reports go straight to stderr (no allocation, no log lock), addresses as module+offset.
namespace gdk::loader {
namespace {
struct alignas(16) GuardHead {
  uint64_t magic;
  size_t size;
  GuardHead *prev, *next;
  void* made[5];
  void* gone[3];
};
static_assert(sizeof(GuardHead) == 96);
constexpr uint64_t kGuardLive = 0x4C495645B10C4EADull, kGuardGone = 0x474F4E45B10C4EADull;
constexpr size_t kGuardTail = 16, kGuardSmall = 4096, kGuardMiddle = 256u << 10;
struct alignas(64) GuardShard {
  SRWLOCK lock = SRWLOCK_INIT;
  GuardHead* first = nullptr;
  bool broken = false;
  uint32_t at = 0, at_middle = 0;
  GuardHead* small_gone[2048] = {};
  GuardHead* middle_gone[16] = {};
};
GuardShard g_guard[64];
bool guard_on() {
  static const bool on = [] { char v[4] = {}; return GetEnvironmentVariableA("GDK_HEAP_GUARD", v, 4) && v[0] == '1'; }();
  return on;
}
GuardShard& guard_shard(const GuardHead* h) { return g_guard[(reinterpret_cast<uint64_t>(h) >> 4) * 0x9E3779B97F4A7C15ull >> 58]; }
uint8_t* guard_bytes(GuardHead* h) { return reinterpret_cast<uint8_t*>(h + 1); }
bool guard_all(const uint8_t* p, size_t n, uint8_t v) {
  for (; n && (reinterpret_cast<uint64_t>(p) & 7); --n) if (*p++ != v) return false;
  const uint64_t w = v * 0x0101010101010101ull;
  for (; n >= 8; n -= 8, p += 8) if (*reinterpret_cast<const uint64_t*>(p) != w) return false;
  for (; n; --n) if (*p++ != v) return false;
  return true;
}
void guard_tell(const char* what, GuardHead* h, const uint8_t* bytes, size_t n) {
  static std::atomic<uint32_t> told{0};
  if (++told > 60) return;
  char t[2048];
  int at = std::snprintf(t, sizeof t, "heap guard: %s: block %p of %zu bytes (magic %llx)", what, static_cast<void*>(h + 1), h->size, static_cast<unsigned long long>(h->magic));
  const auto stack = [&](const char* name, void* const* pc, int count) {
    at += std::snprintf(t + at, sizeof t - size_t(at), "; %s", name);
    for (int k = 0; k < count && pc[k] && at < 1700; ++k) {
      HMODULE m = nullptr;
      wchar_t w[MAX_PATH] = {};
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(pc[k]), &m)) GetModuleFileNameW(m, w, MAX_PATH);
      const wchar_t* s = std::wcsrchr(w, L'\\');
      at += std::snprintf(t + at, sizeof t - size_t(at), " %ls+0x%llx", s ? s + 1 : w, static_cast<unsigned long long>(static_cast<char*>(pc[k]) - reinterpret_cast<char*>(m)));
    }
  };
  stack("made at", h->made, 5);
  if (h->magic == kGuardGone) stack("freed at", h->gone, 3);
  at += std::snprintf(t + at, sizeof t - size_t(at), "; bytes");
  for (size_t k = 0; k < n && at < 1980; ++k) at += std::snprintf(t + at, sizeof t - size_t(at), " %02x", bytes[k]);
  if (at < 2046) t[at++] = '\n';
  DWORD put = 0;
  WriteFile(GetStdHandle(STD_ERROR_HANDLE), t, DWORD(at), &put, nullptr);
}
void* guard_new(size_t n, void* caller) {
  auto* h = static_cast<GuardHead*>(std::malloc(sizeof(GuardHead) + n + kGuardTail));
  if (!h) return nullptr;
  h->size = n, h->prev = nullptr;
  std::memset(h->made, 0, sizeof h->made + sizeof h->gone);
  if (n >= 48) RtlCaptureStackBackTrace(2, 5, h->made, nullptr);
  if (!h->made[0]) h->made[0] = caller;
  std::memset(guard_bytes(h) + n, 0xFD, kGuardTail);
  h->magic = kGuardLive;
  GuardShard& s = guard_shard(h);
  AcquireSRWLockExclusive(&s.lock);
  if ((h->next = s.first)) s.first->prev = h;
  s.first = h;
  ReleaseSRWLockExclusive(&s.lock);
  return h + 1;
}
void guard_free(GuardHead* h) {  // out of the kept ones
  const size_t n = std::min(h->size, kGuardSmall);
  if (h->magic != kGuardGone || !guard_all(guard_bytes(h), n, 0xDD) || !guard_all(guard_bytes(h) + h->size, kGuardTail, 0xFD)) {
    size_t k = 0;
    while (k < n && guard_bytes(h)[k] == 0xDD) ++k;
    guard_tell(k < n ? "written after it was freed (bytes from the first changed one)" : "damaged after it was freed", h, guard_bytes(h) + k, std::min<size_t>(h->size + kGuardTail - k, 48));
  }
  std::free(h);
}
void guard_delete(void* p, void* caller) {
  auto* h = static_cast<GuardHead*>(p) - 1;
  if (h->magic != kGuardLive) return guard_tell(h->magic == kGuardGone ? "freed twice" : "its head was overwritten", h, reinterpret_cast<uint8_t*>(h), 32);
  if (!guard_all(guard_bytes(h) + h->size, kGuardTail, 0xFD)) guard_tell("written past its end (the bytes there)", h, guard_bytes(h) + h->size, kGuardTail);
  GuardShard& s = guard_shard(h);
  if (h->size >= 48) RtlCaptureStackBackTrace(2, 3, h->gone, nullptr);
  if (!h->gone[0]) h->gone[0] = caller;
  std::memset(guard_bytes(h), 0xDD, std::min(h->size, kGuardSmall));
  std::memset(guard_bytes(h) + h->size, 0xFD, kGuardTail);
  GuardHead* out = h;
  AcquireSRWLockExclusive(&s.lock);
  if (h->next) h->next->prev = h->prev;
  (h->prev ? h->prev->next : s.first) = h->next;
  h->magic = kGuardGone;
  if (h->size <= kGuardSmall) out = std::exchange(s.small_gone[s.at++ % 2048], h);
  else if (h->size <= kGuardMiddle) out = std::exchange(s.middle_gone[s.at_middle++ % 16], h);
  ReleaseSRWLockExclusive(&s.lock);
  if (out) guard_free(out);
}
void guard_sweep_loop() {
  for (uint32_t round = 0;; ++round) {
    Sleep(3000);
    const uint64_t t0 = GetTickCount64();
    uint64_t blocks = 0, bytes = 0;
    for (GuardShard& s : g_guard) {
      if (s.broken) continue;
      AcquireSRWLockExclusive(&s.lock);
      for (GuardHead* h = s.first; h; h = h->next) {
        if (h->magic != kGuardLive) { s.broken = true, guard_tell("found by the sweep: its head was overwritten", h, reinterpret_cast<uint8_t*>(h), 48); break; }
        ++blocks, bytes += h->size;
        uint8_t* const tail = guard_bytes(h) + h->size;
        if (!guard_all(tail, kGuardTail, 0xFD)) guard_tell("found by the sweep: written past its end (the bytes there)", h, tail, kGuardTail), std::memset(tail, 0xFD, kGuardTail);
      }
      ReleaseSRWLockExclusive(&s.lock);
    }
    const uint64_t t1 = GetTickCount64();
    static bool sound = true;
    if (round % 5 == 4 && sound && !HeapValidate(GetProcessHeap(), 0, nullptr)) {
      sound = false;
      static const char t[] = "heap guard: HeapValidate: the process heap is damaged by now\n";
      DWORD put = 0;
      WriteFile(GetStdHandle(STD_ERROR_HANDLE), t, DWORD(sizeof t - 1), &put, nullptr);
    }
    if (round % 20 == 4)
      gdk::log::info("heap guard: {} blocks, {} MiB looked at in {} ms; the whole heap in {} ms: {}", blocks, bytes >> 20, t1 - t0, GetTickCount64() - t1, sound ? "sound" : "damaged");
  }
}
}  // namespace
}  // namespace gdk::loader
