// late_pages.inl (2026-12-26, memory): the title's large graphics blocks get their pages when somebody uses them. Included by xmem.cpp.
// On the console a block of memory is memory. Here two of them, 1,277 and 1,162 MiB, lie mostly under surfaces and textures that this layer keeps as images on the chip: measured from outside in
// exec352, the processor had touched 278 and 702 MiB of them when the title was up, while all 2,439 counted as this process's own (of the 10 GB it may have). Such a block is only reserved now.
// The first access to a place commits 256 KiB there (a vectored handler; zeros, as before); whoever hands such memory to Windows or to the chip commits it first (commit_used), because the kernel
// does not raise the exception but fails. query() tells such pages as what they are for the title: there and writable. GDK_COMMIT_ON_USE=0: committed at once, as before.
namespace late {
constexpr uint64_t kLeast = 64ull << 20, kPiece = 256ull << 10;
struct Range { std::atomic<uint64_t> lo{0}, hi{0}; };  // hi 0: free
Range g_ranges[16];
std::atomic<uint32_t> g_ranges_n{0};
std::atomic<uint64_t> g_reserved{0}, g_given{0}, g_faults{0};
// (2026-12-26) For whom: the title's own accesses, this layer's, what was loaded from the disk, programs of the chip that store there.
enum Who : uint32_t { title, ours, loads, chip, kWhos };
std::atomic<uint64_t> g_by[kWhos]{};
uint64_t g_own_lo = 0, g_own_hi = 0;  // this module (reserve)
// (2026-12-28, hangs) Which pieces of 256 KiB are committed, a bit each: this file commits them all, so it knows. Windows was asked each time, and VirtualQuery walks a region of committed pages one by one to its end before it answers:
// measured 38 ms at the start of 1,277 MiB in use, 57 after a relief of memory, 11 to 14 for 319 MiB. gpuva::ensure asked up to three times for each piece it showed to the chip. Behind every pause of a session of two hours the
// first dispatch that names the whole list of pieces stood there for 2.8 to 6.4 s (pso 52515, "7 x 674810 us, tables 670824"), and some 60 draws and dispatches in between for 0.5 to 1.4 s. GDK_LATE_KNOWN=0: asked each time.
constexpr uint32_t kPieceShift = 18;
constexpr uint64_t kWords = 1024;  // of 64 pieces: 16 GiB for each range
static_assert(kPiece == 1ull << kPieceShift);
std::atomic<uint64_t> g_there[16][kWords]{};
std::atomic<uint64_t> g_answered{0}, g_asked{0}, g_asked_us{0};  // since the last line of the log
std::atomic<uint64_t> g_gone{0};  // how often pages were given back: what Windows said before that may not be noted after it (note)
bool keeps() {
  static const bool v = [] { const char* e = std::getenv("GDK_LATE_KNOWN"); return !(e && *e == '0'); }();
  return v;
}
int range_of(uint64_t a, uint64_t& lo, uint64_t& hi) {  // -1: in none
  for (uint32_t k = 0, n = g_ranges_n.load(std::memory_order_acquire); k < n; ++k) {
    hi = g_ranges[k].hi.load(std::memory_order_acquire), lo = g_ranges[k].lo.load(std::memory_order_relaxed);
    if (a >= lo && a < hi) return int(k);
  }
  return -1;
}
bool known(int k, uint64_t lo, uint64_t a) {  // the piece `a` lies in is committed as a whole
  const uint64_t n = (a >> kPieceShift) - (lo >> kPieceShift);
  return keeps() && n < kWords * 64 && ((g_there[k][n / 64].load(std::memory_order_acquire) >> (n % 64)) & 1);
}
void mark(int k, uint64_t lo, uint64_t hi, uint64_t from, uint64_t to, bool there) {
  for (uint64_t p = from >> kPieceShift; p << kPieceShift < to; ++p) {
    if (from > std::max(lo, p << kPieceShift) || to < std::min(hi, (p + 1) << kPieceShift)) continue;
    if (const uint64_t n = p - (lo >> kPieceShift); n < kWords * 64) there ? g_there[k][n / 64].fetch_or(1ull << (n % 64)) : g_there[k][n / 64].fetch_and(~(1ull << (n % 64)));
  }
}
// [from, to) is committed: the pieces that lie in it as wholes (the range [lo, hi) may begin or end inside one). gone: g_gone before Windows was asked. Another thread may have given some of it back since: then none of it is
// noted, and Windows is asked again next time. (Marked first, looked at then: a forget() that comes between the two takes the marks away itself.)
void note(int k, uint64_t lo, uint64_t hi, uint64_t from, uint64_t to, uint64_t gone) {
  if (!keeps() || g_gone.load() != gone) return;
  mark(k, lo, hi, from, to, true);
  if (g_gone.load() != gone) mark(k, lo, hi, from, to, false);
}
void forget(uint64_t from, uint64_t to) {  // the title gives pages of a block back: called ahead of it and behind it
  ++g_gone;
  for (uint32_t k = 0, n = g_ranges_n.load(std::memory_order_acquire); k < n; ++k) {
    const uint64_t hi = g_ranges[k].hi.load(std::memory_order_acquire), lo = g_ranges[k].lo.load(std::memory_order_relaxed);
    if (!hi || from >= hi || to <= lo) continue;
    for (uint64_t p = std::max(lo, from) >> kPieceShift; p << kPieceShift < std::min(hi, to); ++p)
      if (const uint64_t i = p - (lo >> kPieceShift); i < kWords * 64) g_there[k][i / 64].fetch_and(~(1ull << (i % 64)));
  }
}
SIZE_T ask(uint64_t a, MEMORY_BASIC_INFORMATION& m) {  // Windows, counted
  LARGE_INTEGER t0, t1, f;
  QueryPerformanceCounter(&t0);
  const SIZE_T n = VirtualQuery(reinterpret_cast<const void*>(a), &m, sizeof m);
  QueryPerformanceCounter(&t1), QueryPerformanceFrequency(&f);
  ++g_asked, g_asked_us += uint64_t(t1.QuadPart - t0.QuadPart) * 1000000 / uint64_t(f.QuadPart);
  return n;
}
bool on() {
  static const bool v = [] { const char* e = std::getenv("GDK_COMMIT_ON_USE"); return !(e && *e == '0'); }();
  return v;
}
bool find(uint64_t a, uint64_t& lo, uint64_t& hi) {
  for (uint32_t k = 0, n = g_ranges_n.load(std::memory_order_acquire); k < n; ++k) {
    hi = g_ranges[k].hi.load(std::memory_order_acquire), lo = g_ranges[k].lo.load(std::memory_order_relaxed);
    if (a >= lo && a < hi) return true;
  }
  return false;
}
bool commit(uint64_t lo, uint64_t hi, uint32_t who) {  // what is only reserved of it; pages that are there keep their contents and protection. In the handler, too: no lock, nothing of the heap
  uint64_t first = 0, last = 0;
  const int k = range_of(lo, first, last);
  const uint64_t gone = g_gone.load();
  for (uint64_t at = lo; at < hi;) {
    if (k >= 0 && known(k, first, at)) {
      ++g_answered, at = ((at >> kPieceShift) + 1) << kPieceShift;
      continue;
    }
    MEMORY_BASIC_INFORMATION m{};
    if (!ask(at, m) || m.State == MEM_FREE) return false;
    const uint64_t region = reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize, end = std::min<uint64_t>(hi, region);
    if (m.State == MEM_RESERVE) {
      if (!VirtualAlloc(reinterpret_cast<void*>(at), end - at, MEM_COMMIT, PAGE_READWRITE)) return false;
      g_given += end - at, g_by[who] += end - at;
      vkhost::gpuva::appeared(at, end - at);  // (a program that only read there was told zeros until now)
    }
    if (k >= 0) note(k, first, last, at, m.State == MEM_RESERVE ? end : std::min(last, region), gone);
    at = end;
  }
  if (k >= 0) note(k, first, last, lo, hi, gone);  // (a piece that came in two parts)
  return true;
}
LONG CALLBACK on_access(EXCEPTION_POINTERS* x) {
  const EXCEPTION_RECORD& r = *x->ExceptionRecord;
  if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r.NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
  const uint64_t a = r.ExceptionInformation[1];
  uint64_t lo = 0, hi = 0;
  if (!find(a, lo, hi)) return EXCEPTION_CONTINUE_SEARCH;
  const DWORD error = GetLastError();  // (the code that is interrupted may be about to ask for it)
  MEMORY_BASIC_INFORMATION m{};
  LONG verdict = EXCEPTION_CONTINUE_SEARCH;
  if (VirtualQuery(reinterpret_cast<const void*>(a), &m, sizeof m)) {
    if (m.State == MEM_RESERVE) {
      const uint64_t from = std::max(lo, a & ~(kPiece - 1));
      if (const int k = range_of(from, lo, hi); k >= 0 && known(k, lo, from)) forget(from, from + kPiece);  // (whoever took the page away, and by whatever way: it is not there)
      const uint64_t by = x->ContextRecord->Rip;
      if (commit(from, std::min(hi, (a & ~(kPiece - 1)) + kPiece), by >= g_own_lo && by < g_own_hi ? ours : title)) ++g_faults, verdict = EXCEPTION_CONTINUE_EXECUTION;
    } else if (m.State == MEM_COMMIT && m.Protect == PAGE_READWRITE && r.ExceptionInformation[0] <= 1) {
      verdict = EXCEPTION_CONTINUE_EXECUTION;  // another thread was there first
    }
  }
  SetLastError(error);
  return verdict;
}
void* reserve(uint64_t size, MEM_EXTENDED_PARAMETER* ext, ULONG ext_count) {  // null: do it the usual way
  const uint32_t k = g_ranges_n.load();
  if (!on() || size < kLeast || k >= std::size(g_ranges)) return nullptr;
  static PVOID handler = [] {
    HMODULE own = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&on_access), &own)) {
      const auto* const image = reinterpret_cast<const uint8_t*>(own);
      const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
      g_own_lo = reinterpret_cast<uint64_t>(image), g_own_hi = g_own_lo + nt->OptionalHeader.SizeOfImage;
    }
    return AddVectoredExceptionHandler(1, &on_access);  // (in front of the one that writes crash reports)
  }();
  if (!handler) return nullptr;
  keeps();  // (read here, not in the handler)
  void* const p = g_virtual_alloc2(GetCurrentProcess(), nullptr, size, MEM_RESERVE, PAGE_READWRITE, ext, ext_count);
  if (!p) return nullptr;
  g_ranges[k].lo.store(reinterpret_cast<uint64_t>(p), std::memory_order_relaxed);
  g_ranges[k].hi.store(reinterpret_cast<uint64_t>(p) + size, std::memory_order_release);
  g_ranges_n.store(k + 1, std::memory_order_release);
  g_reserved += size;
  log::info("xmem: {} + {} MiB: its pages are committed when they are used (GDK_COMMIT_ON_USE)", p, size >> 20);
  return p;
}
void released(uint64_t base) {
  for (uint32_t k = 0, n = g_ranges_n.load(); k < n; ++k)
    if (g_ranges[k].lo.load() == base && g_ranges[k].hi.load()) forget(base, g_ranges[k].hi.load());
  for (uint32_t k = 0, n = g_ranges_n.load(); k < n; ++k)
    if (g_ranges[k].lo.load() == base && g_ranges[k].hi.load()) g_reserved -= g_ranges[k].hi.load() - base, g_ranges[k].hi.store(0), g_ranges[k].lo.store(0);
}
}  // namespace late
