// xcrdapi.dll: the console DirectStorage runtime (Subsystem 4).
//
// The console factory (interface {62959d11-d45f-4884-a0a3-f7862ea243ae}) differs from PC
// DirectStorage's. Its slot numbers and structure layouts below were learned from observing the
// title's calls and from reading VIctory's notes on the same title (format knowledge only; no
// code was taken; see docs/architecture.md, "Clean-room rules"):
//
//   factory      slot 4  OpenFile(const wchar_t* path, iid, out)
//                slot 5  CreateStatusArray(UINT32 capacity, const char* name, iid, out)
//                slot 8  SetStagingBufferSize(UINT32 bytes)   (the title asks for 32 MiB)
//                slot 10 CreateQueue(const QueueDesc*, iid, out)
//   status array slot 3  IsComplete(UINT32 index) -> bool, slot 4 GetResult(UINT32 index) -> HRESULT
//   queue        slot 3  EnqueueRequest(const Request*), slot 4 EnqueueStatus(array, UINT32 index),
//                slot 6  Submit(), slot 8 Close()
//
// This first implementation runs requests synchronously, in queue order, when the title submits
// (or when a queue is half full, as the console does). A status entry gets the first failure
// since the previous status entry on its queue, else S_OK. Supported: file and memory sources,
// raw and zlib (RFC 1950) payloads into a plain destination address. Not yet: BCPack payloads
// (a console texture codec) and destinations given as physical pages (they need the xmem
// physical-page APIs); those requests fail, each kind logged once. Other slots log and fail.

#include "common/asks_log.h"
#include "common/inflate.h"
#include "common/held_first.h"
#include "common/starved.h"
#include "hle/xcrdapi/bcpack.h"
#include "common/log.h"
#include "common/strings.h"
#include "hle/shim_registry.h"
#include "hle/vfs.h"
#include "hle/diag_vmhist.h"
#include "hle/xmem/xmem.h"
#include "hle/diag_loads.h"
#include "common/pictures.h"
#include "common/title_clock.h"

#include <set>
#include <map>
#include <intrin.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <algorithm>
#include <utility>
#include <thread>
#include <vector>

namespace gdk::hle::xcrdapi {
namespace {

constexpr GUID kFactoryIid = {0x62959d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae}};

std::string guid_text(const GUID* g) {
  if (!g) return "(null)";
  return std::format("{{{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}}}", g->Data1, g->Data2, g->Data3,
                     g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}
std::string text(const char* s) { return s ? std::string(s) : std::string(); }

using Slot = void*;
template <class F>
Slot S(F f) {
  return reinterpret_cast<Slot>(f);
}

// Every object starts with its method table (the title calls through it), then our reference
// count and a deleter. No C++ virtual functions: a hidden vptr would sit at offset 0.
struct Header {
  const Slot* vtbl;
  std::atomic<long> refs;
  void (*destroy)(Header*);
};

ULONG STDMETHODCALLTYPE add_ref(Header* self) { return ULONG(++self->refs); }
ULONG STDMETHODCALLTYPE release(Header* self) {
  const long n = --self->refs;
  if (n == 0 && self->destroy) self->destroy(self);
  return ULONG(n);
}
HRESULT STDMETHODCALLTYPE query_interface(Header* self, const GUID* iid, void** out) {
  log::debug("dstorage: QueryInterface({}) on an object: answered with itself", guid_text(iid));
  if (!out) return E_POINTER;
  *out = self;
  add_ref(self);
  return S_OK;
}
template <int N>
HRESULT STDMETHODCALLTYPE missing(Header*, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  log::warn("dstorage: unimplemented slot {} called (0x{:x}, 0x{:x}, 0x{:x}, 0x{:x}) from {}", N, a, b, c, d,
            _ReturnAddress());
  return E_NOTIMPL;
}

template <class T>
void destroy_as(Header* h) {
  delete reinterpret_cast<T*>(h);
}

// ---- files ---------------------------------------------------------------------------------------

struct File {
  Header h;
  HANDLE handle;
  std::wstring path;
  HANDLE direct = INVALID_HANDLE_VALUE;  // (2026-12-26) past the file cache, its reads end at the reader's port (reader.inl)
};
void destroy_file(Header* h) {
  auto* f = reinterpret_cast<File*>(h);
  if (f->direct != INVALID_HANDLE_VALUE) CloseHandle(f->direct);
  if (f->handle != INVALID_HANDLE_VALUE) CloseHandle(f->handle);
  delete f;
}
const std::array<Slot, 8> kFileVtbl = {S(&query_interface), S(&add_ref), S(&release), S(&missing<3>), S(&missing<4>), S(&missing<5>),
                                        S(&missing<6>), S(&missing<7>)};

// ---- status arrays -------------------------------------------------------------------------------

constexpr HRESULT kPending = E_PENDING;

struct Look {  // (GDK_DSTORAGE_ASKS) the title's looks at an entry since it was put into a queue
  std::atomic<int64_t> first{0}, last{0};
  std::atomic<uint32_t> n{0};
  std::atomic<bool> seen{true};
};
struct StatusArray {
  Header h;
  std::vector<std::atomic<HRESULT>> entries;
  uint32_t id = 0;
  std::vector<Look> looks;
  std::vector<std::atomic<int64_t>> ready;  // (GDK_DSTORAGE_PACE) an entry is not told before this moment
};
int64_t pace_mib() {  // pace.inl
  static const int64_t n = [] { const char* v = std::getenv("GDK_DSTORAGE_PACE"); return v && *v ? int64_t(std::clamp(std::atoi(v), 0, 100000)) : int64_t(0); }();
  return n;
}
bool held_back(const StatusArray* a, UINT32 index) {
  return pace_mib() && index < a->ready.size() && asks::now() < a->ready[index].load(std::memory_order_relaxed);
}
void note_look(StatusArray* a, UINT32 index, bool done, char how) {
  if (index >= a->looks.size()) return;
  Look& k = a->looks[index];
  if (k.seen.load(std::memory_order_relaxed)) return;
  const int64_t now = asks::now();
  if (!done) {
    int64_t none = 0;
    k.first.compare_exchange_strong(none, now), k.last.store(now), ++k.n;
    return;
  }
  if (!k.seen.exchange(true)) asks::line("I %lld %u.%u %u %u %lld %lld %c\n", now, a->id, index, uint32_t(GetCurrentThreadId()), k.n.load(), k.first.load(), k.last.load(), how);
}
bool STDMETHODCALLTYPE status_is_complete(StatusArray* self, UINT32 index) {
  const bool done = index < self->entries.size() && self->entries[index].load(std::memory_order_acquire) != kPending && !held_back(self, index);
  if (asks::on()) note_look(self, index, done, 'c');
  return done;
}
HRESULT STDMETHODCALLTYPE status_result(StatusArray* self, UINT32 index) {
  const HRESULT hr = index >= self->entries.size() ? E_INVALIDARG : held_back(self, index) ? kPending : self->entries[index].load(std::memory_order_acquire);
  if (asks::on()) note_look(self, index, hr != kPending, 'r');
  return hr;
}
const std::array<Slot, 5> kStatusVtbl = {S(&query_interface), S(&add_ref), S(&release), S(&status_is_complete), S(&status_result)};

// ---- requests ------------------------------------------------------------------------------------

// A read request as the title builds it (0x48 bytes).
struct Request {
  uint64_t options;
  void* destination;          // an address; with kPageDestination an array of 64 KiB page numbers
  uint64_t page_offset;       // with kPageDestination: offset into the first page (low 16 bits)
  uint32_t destination_size;
  const void* source;         // our File object; with kMemorySource an address
  uint64_t offset;
  uint32_t source_size;
  uint32_t intermediate_size;
  uint64_t tag;
  const char* name;
};
static_assert(sizeof(Request) == 0x48);

constexpr uint64_t kZlib = 1;
constexpr uint64_t kBcpackMask = 0xFull << 1;
constexpr uint64_t kPageDestination = 1ull << 21;
constexpr uint64_t kMemorySource = 1ull << 22;
constexpr uint64_t kKnownOptions = kZlib | kBcpackMask | kPageDestination | kMemorySource;

std::atomic<uint64_t> g_requests{0}, g_bytes{0}, g_failed{0};
std::atomic<uint64_t> g_bcpack_done{0}, g_bcpack_failed{0};
std::atomic<int64_t> g_read_us{0}, g_zip_us{0}, g_bc_us{0};  // (2026-12-25) of all threads together, since the last 10 s line
int64_t clock_us() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::atomic<bool> g_warned_bcpack{false}, g_warned_options{false};

HRESULT from_win32(DWORD e) { return HRESULT_FROM_WIN32(e ? e : ERROR_READ_FAULT); }

// (2026-12-25) Reads run side by side. Windows lets one read at a time through a handle opened without FILE_FLAG_OVERLAPPED, whatever the number of threads: in exec323 the loader's
// threads stood in ReadFile for up to 83 s in 10 s, on an SSD. GDK_DSTORAGE_ONE_READ=1: as before.
bool parallel_reads() {
  static const bool on = [] { const char* v = std::getenv("GDK_DSTORAGE_ONE_READ"); return !(v && *v == '1'); }();
  return on;
}
bool read_at(HANDLE h, void* into, uint32_t bytes, uint64_t offset, DWORD* got) {
  xmem::commit_used(reinterpret_cast<uint64_t>(into), bytes);
  OVERLAPPED ov{};
  ov.Offset = DWORD(offset), ov.OffsetHigh = DWORD(offset >> 32);
  if (!parallel_reads()) return ReadFile(h, into, bytes, got, &ov);
  struct Event {
    HANDLE h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Event() { if (h) CloseHandle(h); }
  };
  thread_local Event e;  // one each: the handle's own signal would be shared by all reads of the file
  ov.hEvent = e.h;
  if (!ReadFile(h, into, bytes, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) return false;
  return GetOverlappedResult(h, &ov, got, TRUE);
}

HRESULT run_request(const Request& r) {
  ++g_requests;
  if (r.options & ~kKnownOptions) {
    if (!g_warned_options.exchange(true)) log::warn("dstorage: request options 0x{:x} have unknown bits; such requests fail", r.options);
    return E_NOTIMPL;
  }
  const uint32_t bc = uint32_t((r.options & kBcpackMask) >> 1);
  if (!r.destination) return E_INVALIDARG;
  // GDK_DSTORAGE_LOG_DEST=<file> (diagnosis, 2026-12-09): every request's destination, to check that
  // streamed texture data reaches the addresses the draws read: "P <first page hex> <pages> <offset> <bytes>"
  // or "V <address hex> <bytes>".
  if (static FILE* dl = [] { const char* p = std::getenv("GDK_DSTORAGE_LOG_DEST"); return p && *p ? std::fopen(p, "w") : nullptr; }(); dl) {
    static std::mutex m;
    std::lock_guard g(m);
    if (r.options & kPageDestination) {
      const auto* pg = static_cast<const uint64_t*>(r.destination);
      const uint64_t pages = (uint64_t(r.page_offset & 0xFFFF) + r.destination_size + 0xFFFF) >> 16;
      std::fprintf(dl, "P %llx %llu %x %u", (unsigned long long)pg[0], (unsigned long long)pages, unsigned(r.page_offset), unsigned(r.destination_size));
      for (uint64_t k = 1; k < pages && k < 64; ++k) std::fprintf(dl, " %llx", (unsigned long long)pg[k]);
      std::fputc(10, dl);
    } else {
      std::fprintf(dl, "V %llx %u%c", (unsigned long long)uintptr_t(r.destination), unsigned(r.destination_size), 10);
    }
    std::fflush(dl);
  }
  if (r.options & kPageDestination) {
    // The destination is a list of 64 KiB physical page numbers: stage the payload, then write
    // it into the pages (xmem). The low 16 bits of page_offset say where in the first page.
    {  // 2026-12-08 audit: page-destination requests whose page offset reaches past the first page
      static std::atomic<uint64_t> n{0}, high{0};
      const uint64_t k = ++n;
      if (r.page_offset >> 16) ++high;
      if ((r.page_offset >> 16 && high.load() <= 16) || (k & (k - 1)) == 0)
        log::info("dstorage: page-destination request #{}: page_offset 0x{:x}, {} bytes, options 0x{:x}, first pages {:x} {:x} ({} with offset >= 64 KiB so far)", k,
                  r.page_offset, r.destination_size, r.options, static_cast<const uint64_t*>(r.destination)[0],
                  r.destination_size + (r.page_offset & 0xFFFF) > 0x10000 ? static_cast<const uint64_t*>(r.destination)[1] : 0, high.load());
    }
    Request staged_req = r;
    std::vector<uint8_t> buffer(r.destination_size);
    staged_req.options &= ~kPageDestination;
    staged_req.destination = buffer.data();
    const HRESULT hr = run_request(staged_req);
    if (FAILED(hr)) return hr;
    if (!xmem::write_pages(static_cast<const uint64_t*>(r.destination), r.page_offset & 0xFFFF, buffer.data(), buffer.size())) {
      static std::atomic<uint64_t> lost{0};
      if (const uint64_t k = ++lost; (k & (k - 1)) == 0)
        log::warn("dstorage: a page-destination write failed (unknown page or host error), #{}: first page {:#x}, {} bytes at +{:#x}", k,
                  static_cast<const uint64_t*>(r.destination)[0], r.destination_size, r.page_offset & 0xFFFF);
      return E_INVALIDARG;
    }
    if (vmhist::enabled()) {
      const auto* pg = static_cast<const uint64_t*>(r.destination);
      uint64_t at = r.page_offset & 0xFFFF, left = r.destination_size;
      for (size_t k = 0; left; ++k) {
        const uint64_t part = std::min<uint64_t>(left, 0x10000 - at);
        vmhist::record("disk write", vmhist::kPhysical | (pg[k] * 4096 + at), part, r.offset, uint64_t(reinterpret_cast<uintptr_t>(r.source)), r.options, nullptr);
        left -= part, at = 0;
      }
    }
    return S_OK;
  }
  if (const uint64_t to = uint64_t(reinterpret_cast<uintptr_t>(r.destination)); vmhist::enabled() && to < (1ull << 40)) {  // title memory by its address (pages are recorded above), and by its page
    vmhist::record("disk write", to, r.destination_size, r.offset, uint64_t(reinterpret_cast<uintptr_t>(r.source)), r.options, nullptr);
    for (uint64_t at = to, end = to + r.destination_size, page = 0; at < end;) {
      const uint64_t part = std::min<uint64_t>(end - at, 0x10000 - (at & 0xFFFF));
      if (xmem::page_at(at, page)) vmhist::record("disk write", vmhist::kPhysical | (page * 4096 + (at & 0xFFFF)), part, r.offset, uint64_t(reinterpret_cast<uintptr_t>(r.source)), r.options, nullptr);
      at += part;
    }
  }
  // Source bytes.
  const int64_t begun = clock_us();
  std::vector<uint8_t> staged;
  const uint8_t* src = nullptr;
  if (r.options & kMemorySource) {
    src = static_cast<const uint8_t*>(r.source) + r.offset;
  } else {
    auto* f = reinterpret_cast<const File*>(r.source);
    if (!f || f->handle == INVALID_HANDLE_VALUE) return E_INVALIDARG;
    const bool raw = !(r.options & kZlib) && !bc;
    uint8_t* into = raw ? static_cast<uint8_t*>(r.destination) : (staged.resize(r.source_size), staged.data());
    if (raw && r.source_size > r.destination_size) return E_INVALIDARG;
    DWORD got = 0;
    if (!read_at(f->handle, into, r.source_size, r.offset, &got)) return from_win32(GetLastError());
    if (got != r.source_size) return HRESULT_FROM_WIN32(ERROR_HANDLE_EOF);
    g_read_us += clock_us() - begun;
    if (raw) {
      g_bytes += got;
      return S_OK;
    }
    src = staged.data();
  }
  // BCPack (option bits 1-4 = the BC number), after zlib when both are set (the console's order).
  if (bc) {
    std::string why;
    const bcpack::Tables* tables = bcpack::process_tables(&why);
    if (!tables) {
      ++g_bcpack_failed;
      return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }
    std::span<const uint8_t> packed{src, r.source_size};
    std::optional<Inflated> inflated;
    if (r.options & kZlib) {
      const int64_t zip = clock_us();
      inflated = zlib_inflate(packed, r.intermediate_size ? r.intermediate_size : (64u << 20));
      g_zip_us += clock_us() - zip;
      if (!inflated) {
        ++g_bcpack_failed;
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
      }
      packed = inflated->bytes;
    }
    size_t used = 0;
    const int64_t unpacked = clock_us();
    if (!bcpack::decode(bc, packed, {static_cast<uint8_t*>(r.destination), r.destination_size}, *tables, &why, &used)) {
      if (++g_bcpack_failed <= 8) log::warn("dstorage: BCPack (BC{}) request of {} -> {} bytes failed: {}", bc, packed.size(), r.destination_size, why);
      return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    g_bc_us += clock_us() - unpacked;
    const uint64_t n = ++g_bcpack_done;
    g_bytes += r.destination_size;
    if ((n & (n - 1)) == 0)
      log::info("dstorage: BCPack requests decoded: {} (latest BC{}, lanes took {} of {} packed bytes -> {} bytes), {} failed", n, bc, used, packed.size(),
                r.destination_size, g_bcpack_failed.load());
    // GDK_BCPACK_DUMP=<dir> (diagnostics): the first 32 decoded outputs, bc<N>_<n>_<bytes>.bin.
    if (static const char* dump = std::getenv("GDK_BCPACK_DUMP"); dump && *dump && n <= 32) {
      const std::string path = std::format("{}\\bc{}_{:02}_{}.bin", dump, bc, n, r.destination_size);
      if (FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(r.destination, 1, r.destination_size, f);
        std::fclose(f);
      }
    }
    return S_OK;
  }
  if (!(r.options & kZlib)) {  // memory source, raw: a copy
    if (r.source_size > r.destination_size) return E_INVALIDARG;
    std::memcpy(r.destination, src, r.source_size);
    g_bytes += r.source_size;
    return S_OK;
  }
  const int64_t zip = clock_us();
  auto out = zlib_inflate({src, r.source_size}, r.destination_size);
  g_zip_us += clock_us() - zip;
  if (!out || out->bytes.size() != r.destination_size) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
  std::memcpy(r.destination, out->bytes.data(), out->bytes.size());
  g_bytes += out->bytes.size();
  return S_OK;
}

// ---- queues --------------------------------------------------------------------------------------

struct QueueDesc {
  uint64_t source_type;
  uint16_t capacity;
  int8_t priority;
  const char* name;
  uint64_t unknown;  // the title sets 1
};

struct Command {
  bool is_status = false;
  Request request{};
  StatusArray* array = nullptr;
  UINT32 index = 0;
  std::shared_ptr<std::vector<uint64_t>> pages;  // (in the background) our copy of a page destination's list
};
#include "hle/xcrdapi/reader.inl"
#include "hle/xcrdapi/pace.inl"

struct Queue {
  Header h;
  std::mutex lock;
  // 2026-12-08: held for the whole of a drain, so that two threads' Submits (or a Submit and a
  // half-full self-submission) run the queue's commands strictly in enqueue order: a status entry
  // must not report completion while an earlier batch is still being written by another thread.
  std::mutex drain_lock;
  std::vector<Command> pending;
  uint32_t capacity = 0;
  HRESULT first_failure = S_OK;  // since the previous status entry
  bool closed = false;
  bool holding = false;  // (lock) what is pending waits for the title's Submit
  uint32_t id = 0;
  std::string name;
  struct Batch { std::vector<Command> work; int64_t at = 0; };
  std::deque<Batch> submitted;  // (drain_lock) handed to the background, oldest first
  bool running = false;         // (drain_lock) a runner has this queue
};
// (2026-12-24, speed) Submit hands its batch to threads of ours and returns, as on the console; until now it read and unpacked everything itself, some 10 MB a
// time, while the title's loading thread stood still. The order within a queue stays; different queues run side by side. GDK_DSTORAGE_ASYNC=<runners>, 0: as before.
unsigned background_runners() {
  static const unsigned n = [] { const char* v = std::getenv("GDK_DSTORAGE_ASYNC"); return v && *v ? unsigned(std::min(8, std::max(0, std::atoi(v)))) : 3u; }();
  return n;
}
struct Tally {  // the last 10 s
  std::mutex m;
  int64_t since = clock_us(), in_submit = 0, work = 0, longest = 0, late = 0;
  uint64_t batches = 0, requests = 0, bytes = 0;
};
Tally& tally() { static Tally t; return t; }
void tell_tally() {  // the caller holds its lock
  Tally& t = tally();
  const int64_t now = clock_us();
  if (now - t.since < 10'000'000) return;
  const uint64_t r = g_requests.load(), b = g_bytes.load();
  log::info("dstorage: last {:.0f} s: {} batches, {} requests, {} MiB; the title's threads were in Submit for {:.0f} ms; the work took {:.0f} ms, one batch at most {:.0f} ms, "
            "done at most {:.0f} ms after its Submit; all threads: reading {} ms, zlib {} ms, BCPack {} ms; ahead of them {} reads, {} MiB",
            double(now - t.since) / 1e6, t.batches, r - t.requests, (b - t.bytes) >> 20, double(t.in_submit) / 1e3, double(t.work) / 1e3, double(t.longest) / 1e3, double(t.late) / 1e3,
            g_read_us.exchange(0) / 1000, g_zip_us.exchange(0) / 1000, g_bc_us.exchange(0) / 1000, g_runs.exchange(0), g_run_bytes.exchange(0) >> 20);
  t.since = now, t.in_submit = t.work = t.longest = t.late = 0, t.batches = 0, t.requests = r, t.bytes = b;
}

// 2026-12-07: a queue that fills to half its capacity runs its requests itself (as the console
// does), but only up to the first read whose destination is a list of physical pages: that one and
// everything after it (in order) waits for the title's Submit, since the title may still be setting
// up the pages it reads into. (A behavioural fact noted by the private reference emulator, which
// reaches the world on this title.) Tested 2026-12-07: the title's one self-submission, at its start, held nothing.
// (2026-12-25) On by default. A second self-submission happens in about every third run, when the story loads: of the 39 runs exec298 .. exec338, 13 had one, and in
// all 13 requests failed because their page lists were not filled yet (239 to 3,704 where they were counted; exec338 ended before that); in the 26 others none did. A list with an old number in it writes into somebody else's page without a word.
// GDK_DSTORAGE_HOLD_PAGES=0: as before.
bool eager_pages() {
  static const bool on = [] { const char* v = std::getenv("GDK_DSTORAGE_HOLD_PAGES"); return v && *v == '0'; }();
  return on;
}
std::atomic<uint64_t> g_half_full_drains{0}, g_held_for_submit{0}, g_submits{0}, g_drained_total{0};
// Takes what is enqueued. `submit`: the title's Submit (everything); otherwise a half-full self-submission (see above).
std::vector<Command> take_commands(Queue* q, bool submit) {
  std::vector<Command> work;
  size_t held = 0;
  {
    std::lock_guard g(q->lock);
    if (submit || eager_pages()) {
      work.swap(q->pending);
    } else {
      size_t k = 0;
      while (k < q->pending.size() && (q->pending[k].is_status || !(q->pending[k].request.options & kPageDestination))) ++k;
      work.assign(q->pending.begin(), q->pending.begin() + k);
      q->pending.erase(q->pending.begin(), q->pending.begin() + k);
      held = q->pending.size();
    }
    q->holding = held != 0;
  }
  if (submit) ++g_submits;
  else {
    const uint64_t n = ++g_half_full_drains;
    g_held_for_submit += held;
    if (n <= 8 || (n & (n - 1)) == 0)
      log::info("dstorage: queue '{}' half full: ran {} command(s), {} held for the title's Submit (page destinations); {} self-submissions so far",
                q->name, work.size(), held, n);
  }
  g_drained_total += work.size();
  return work;
}
// (2026-12-25) Where a batch must not run side by side: a request that reads or writes memory an earlier one of the same batch still fills (its data would be half finished, and
// nothing would tell) starts only once everything before it is done. Destinations that are lists of pages count by page.
std::vector<size_t> order_cuts(const std::vector<Command>& work) {
  std::vector<size_t> cuts;
  std::map<uint64_t, uint64_t> bytes;  // begin -> end of what the requests since the last cut fill, addresses
  std::set<uint64_t> pages;
  static std::atomic<uint64_t> seen{0}, reads{0}, writes{0};
  const auto hits = [&](uint64_t lo, uint64_t hi) {
    auto it = bytes.lower_bound(hi);
    return it != bytes.begin() && std::prev(it)->second > lo;
  };
  for (size_t i = 0; i < work.size(); ++i) {
    if (work[i].is_status) continue;
    const Request& r = work[i].request;
    ++seen;
    const bool paged = r.options & kPageDestination;
    const uint64_t to = uint64_t(reinterpret_cast<uintptr_t>(r.destination)), from = uint64_t(reinterpret_cast<uintptr_t>(r.source)) + r.offset;
    std::span<const uint64_t> list;
    if (paged && r.destination && r.destination_size)
      list = {static_cast<const uint64_t*>(r.destination), size_t(((r.page_offset & 0xFFFF) + r.destination_size + 0xFFFF) >> 16)};
    const bool reads_one = (r.options & kMemorySource) && hits(from, from + r.source_size);
    // (two requests may fill different parts of one page: only a list that names whole pages again counts)
    const bool writes_one = paged ? (r.page_offset & 0xFFFF) == 0 && r.destination_size >= 65536 && std::any_of(list.begin(), list.end(), [&](uint64_t p) { return pages.contains(p); })
                                  : hits(to, to + r.destination_size);
    if (reads_one || writes_one) {
      const uint64_t n = reads_one ? ++reads : ++writes;
      if ((n & (n - 1)) == 0)
        log::info("dstorage: a request {} memory that an earlier one of its batch fills, #{} of {} requests: it waits (source {:#x} + {}, destination {:#x} + {}, options {:#x})",
                  reads_one ? "reads" : "writes", n, seen.load(), from, r.source_size, to, r.destination_size, r.options);
      cuts.push_back(i), bytes.clear(), pages.clear();
    }
    if (paged) pages.insert(list.begin(), list.end());
    else if (r.destination_size) {
      auto& end = bytes[to];
      end = std::max(end, to + r.destination_size);
    }
  }
  return cuts;
}
// (2026-12-26, speed) Threads of ours that take the requests of whatever batches are under way, one request at a time and batch by batch in turn. Each batch had three threads of its own, made
// for it and gone with it. Since the title's loading threads no longer wait in queue slot 31 our time is what a round of loads takes: in exec347 the title saw a batch 1 ms after it was done
// and asked again 1.3 ms later, while the batch itself took 20 to 350 ms, a third of it in reads, and more than half of the processors had nothing to do.
// GDK_DSTORAGE_THREADS=<how many> (8); 0: threads for each batch, as before.
struct Helpers {
  struct Call {
    const std::function<bool()>* one;  // does one request; false: none is left
    unsigned inside = 0;               // helpers that are in it
  };
  std::mutex m;
  std::condition_variable wake, left;
  std::deque<Call*> calls;  // (m) those with requests left; the next helper goes to the first
  const unsigned count;
  Helpers(unsigned n, bool low) : count(n) {
    for (unsigned k = 0; k < n; ++k)
      std::thread([this, low] {
        if (low) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::unique_lock l(m);
        for (;;) {
          wake.wait(l, [&] { return !calls.empty(); });
          Call* const c = calls.front();
          calls.pop_front(), calls.push_back(c), ++c->inside;
          l.unlock();
          const bool more = (*c->one)();
          l.lock();
          if (!more) std::erase(calls, c);
          if (!--c->inside) left.notify_all();
        }
      }).detach();
  }
  void run(const std::function<bool()>& one, size_t requests) {  // on this thread and on helpers; back when all are done
    Call c{&one};
    {
      std::lock_guard g(m);
      calls.push_back(&c);
    }
    for (size_t k = std::min<size_t>(count, requests - 1); k--;) wake.notify_one();
    while (one()) {}
    std::unique_lock l(m);
    std::erase(calls, &c);
    left.wait(l, [&] { return !c.inside; });
  }
};
Helpers* helpers() {
  static Helpers* const h = [] {
    const char *v = std::getenv("GDK_DSTORAGE_THREADS"), *p = std::getenv("GDK_DSTORAGE_LOW_PRIORITY"), *one = std::getenv("GDK_DSTORAGE_PARALLEL");
    const unsigned n = one && *one == '0' ? 0u : v && *v ? unsigned(std::min(16, std::max(0, std::atoi(v)))) : 8u;
    return n ? new Helpers(n, !(p && *p == '0')) : nullptr;  // (never destroyed: its threads end with the process)
  }();
  return h;
}
void run_commands(Queue* q, std::vector<Command>& work) {
  // 2026-12-09 (loading stutter): the requests between two status entries are independent (their own
  // file offsets and destinations), so they run on several threads, as the console's decompression
  // hardware works through a batch; failures are still applied in enqueue order and a status entry is
  // written only after every request before it finished. GDK_DSTORAGE_PARALLEL=0: one by one.
  static const unsigned workers = [] {
    const char* v = std::getenv("GDK_DSTORAGE_PARALLEL");
    if (v && *v == '0') return 1u;
    const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
    return std::min(6u, hw - 1);
  }();
  if (workers > 1) {
    std::string why;
    (void)bcpack::process_tables(&why);  // loaded once, before any parallel use
  }
  // (2026-12-25) A status entry is written as soon as every request in front of it is done, and the requests of a whole batch run side by side. Until now all of a batch's entries
  // were written at its end, up to 3 s late (exec322), and requests with an entry behind every one to three of them ran one by one: the ground of the prison yard arrived 45 s into
  // its scene. GDK_DSTORAGE_EARLY=0: as before (entries at the end, runs of fewer than four one by one).
  static const bool early = [] { const char* v = std::getenv("GDK_DSTORAGE_EARLY"); return !(v && *v == '0'); }();
  std::vector<HRESULT> results(work.size(), S_OK);
  std::vector<uint8_t> done(work.size(), 0);  // under `order`
  std::mutex order;
  size_t head = 0;  // everything in front of it is done and told, in the order the title gave it
  const auto tell = [&](size_t to) {  // the caller holds `order`
    for (; head < to && (work[head].is_status || done[head]); ++head) {
      Command& c = work[head];
      if (!c.is_status) {
        if (FAILED(results[head])) {
          ++g_failed;
          if (q->first_failure == S_OK) q->first_failure = results[head];
        }
      } else {
        c.array->entries[c.index].store(q->first_failure, std::memory_order_release);
        if (asks::on()) asks::line("D %lld %u.%u %lx\n", asks::now(), c.array->id, c.index, static_cast<unsigned long>(q->first_failure));
        q->first_failure = S_OK;
        release(&c.array->h);
      }
    }
  };
  const std::function<void(size_t, HRESULT)> finished = [&](size_t i, HRESULT hr) {
    if (SUCCEEDED(hr)) note_load(work[i].request);
    std::lock_guard g(order);
    results[i] = hr, done[i] = 1;
    if (early) tell(work.size());
  };
  const auto one = [&](size_t i) {
    if (!work[i].is_status) finished(i, run_request(work[i].request));
  };
  auto run_segment = [&](size_t from, size_t to) {
    if (Reader* const r = reader()) return r->run(work, from, to, finished);  // (2026-12-26)
    const size_t n = to - from;
    if (workers <= 1 || n < (early ? 2u : 4u)) {
      for (size_t i = from; i < to; ++i) one(i);
      return;
    }
    std::atomic<size_t> next{from};
    if (Helpers* const h = background_runners() ? helpers() : nullptr) {
      return h->run([&] {
        const size_t i = next.fetch_add(1);
        if (i < to) one(i);
        return i + 1 < to;
      }, n);
    }
    auto body = [&] {
      for (size_t i; (i = next.fetch_add(1)) < to;) one(i);
    };
    std::vector<std::thread> pool;
    const unsigned extra = unsigned(std::min<size_t>(background_runners() ? std::min(workers, 4u) : workers, n)) - 1;
    // (2026-12-14) the extra decode threads run below normal priority, so the game's own threads win the CPU while
    // it loads (the loading screen's freezes are the game's loading thread; 4-core laptop). GDK_DSTORAGE_LOW_PRIORITY=0 off.
    static const bool low = [] { const char* v = std::getenv("GDK_DSTORAGE_LOW_PRIORITY"); return !(v && *v == '0'); }();
    for (unsigned t = 0; t < extra; ++t)
      pool.emplace_back([&body] {
        if (low) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        body();
      });
    body();
    for (auto& t : pool) t.join();
  };
  if (early) {
    size_t from = 0;
    for (const size_t cut : order_cuts(work)) run_segment(from, cut), from = cut;
    run_segment(from, work.size());
  } else {
    size_t seg = 0;
    for (size_t i = 0; i <= work.size(); ++i)
      if (i == work.size() || work[i].is_status) {
        if (i > seg) run_segment(seg, i);
        seg = i + 1;
      }
  }
  {
    std::lock_guard g(order);
    tell(work.size());  // entries with no request behind them, and all of them without `early`
  }
  static std::atomic<uint64_t> next_report{1};
  const uint64_t n = g_requests.load();
  if (n >= next_report.load()) {  // progress at each power of two crossed (a drain can run thousands)
    uint64_t want = next_report.load();
    while (want <= n) want <<= 1;
    next_report = want;
    log::info("dstorage: {} requests run, {} failed, {} MiB written; {} Submits, {} half-full self-submissions", n, g_failed.load(),
              g_bytes.load() >> 20, g_submits.load(), g_half_full_drains.load());
  }
}
// (2026-12-26) GDK_DSTORAGE_ASKS=<file>, diagnosis: in five runs of nine the apartment of the opening film never got its walls, while this loader had nothing left to do. A line a
// request: "<seconds of the day at Submit> <ms until begun> <ms until done> <file, M: memory> <offset> <packed bytes> <bytes> <options> P <pages> | V <address>" (hexadecimal from
// the options on), and "F <file> <path>" when a file first comes up. Read twice: thrown away in between. Never there: never asked for.
void note_asks(const std::vector<Command>& work, int64_t asked, int64_t begun) {
  FILE* const out = asks::file();
  if (!out) return;
  std::mutex& m = asks::lock();
  static std::map<std::wstring, int> files;
  const int64_t done = clock_us();
  SYSTEMTIME t;
  GetLocalTime(&t);
  const double day = t.wHour * 3600.0 + t.wMinute * 60.0 + t.wSecond + t.wMilliseconds * 1e-3 - double(done - asked) * 1e-6;
  std::lock_guard g(m);
  for (const Command& c : work) {
    if (c.is_status) continue;
    const Request& r = c.request;
    std::string from = "M";
    if (!(r.options & kMemorySource) && r.source) {
      const std::wstring& path = static_cast<const File*>(r.source)->path;
      const auto [it, fresh] = files.try_emplace(path, int(files.size()));
      if (fresh) std::fprintf(out, "F %d %s\n", it->second, to_utf8(path).c_str());
      from = std::to_string(it->second);
    }
    std::fprintf(out, "%.3f %.0f %.0f %s %llu %u %u %llx", day, double(begun - asked) * 1e-3, double(done - asked) * 1e-3, from.c_str(), (unsigned long long)r.offset, r.source_size,
                 r.destination_size, (unsigned long long)r.options);
    if (r.options & kPageDestination) {
      const auto* page = static_cast<const uint64_t*>(r.destination);
      const uint64_t n = (uint64_t(r.page_offset & 0xFFFF) + r.destination_size + 0xFFFF) >> 16;
      std::fputs(" P", out);
      for (uint64_t k = 0; page && k < n && k < 4096; ++k) std::fprintf(out, " %llx", (unsigned long long)page[k]);
      std::fputc('\n', out);
    } else {
      std::fprintf(out, " V %llx\n", (unsigned long long)uintptr_t(r.destination));
    }
  }
}
struct Runners {
  std::mutex m;
  std::condition_variable wake;
  std::deque<Queue*> ready;
};
Runners& runners() { static Runners& r = *new Runners; return r; }  // (never destroyed: its threads end with the process)
void run_batch(Queue* q, Queue::Batch& b) {
  const int64_t t0 = clock_us();
  run_commands(q, b.work);
  if (asks::on()) asks::line("B %lld %lld q%u %zu\n", t0, asks::now(), q->id, size_t(std::count_if(b.work.begin(), b.work.end(), [](const Command& c) { return !c.is_status; })));
  note_asks(b.work, b.at, t0);
  for (Command& c : b.work)
    if (!c.is_status && !(c.request.options & kMemorySource) && c.request.source) release(&const_cast<File*>(static_cast<const File*>(c.request.source))->h);
  const int64_t t1 = clock_us();
  Tally& t = tally();
  std::lock_guard g(t.m);
  t.work += t1 - t0, t.longest = std::max(t.longest, t1 - t0), t.late = std::max(t.late, t1 - b.at), ++t.batches;
  tell_tally();
}
void runner() {
  Runners& r = runners();
  for (;;) {
    Queue* q;
    {
      std::unique_lock g(r.m);
      r.wake.wait(g, [&] { return !r.ready.empty(); });
      q = r.ready.front(), r.ready.pop_front();
    }
    for (;;) {
      Queue::Batch b;
      {
        std::lock_guard g(q->drain_lock);
        if (q->submitted.empty()) { q->running = false; break; }
        b = std::move(q->submitted.front()), q->submitted.pop_front();
      }
      run_batch(q, b);
    }
    release(&q->h);
  }
}
void drain(Queue* q, bool submit = true) {
  const int64_t t0 = clock_us();
  if (!background_runners()) {
    std::lock_guard serial(q->drain_lock);
    std::vector<Command> work = take_commands(q, submit);
    run_commands(q, work);
    const int64_t took = clock_us() - t0;
    Tally& t = tally();
    std::lock_guard g(t.m);
    t.in_submit += took, t.work += took, t.longest = std::max(t.longest, took), t.late = std::max(t.late, took), ++t.batches;
    return tell_tally();
  }
  static std::once_flag once;
  std::call_once(once, [] {
    log::info("dstorage: batches run in the background, {} at a time (GDK_DSTORAGE_ASYNC)", background_runners());
    starved::start();
    for (unsigned k = 0; k < background_runners(); ++k) std::thread([] { SetThreadDescription(GetCurrentThread(), L"loads"), runner(); }).detach();
  });
  bool start = false;
  {
    std::lock_guard serial(q->drain_lock);
    Queue::Batch b{take_commands(q, submit), t0};
    if (b.work.empty()) return;
    for (Command& c : b.work) {
      if (c.is_status) continue;
      // The title may let go of the file, and of the list of pages, once Submit is back.
      if (!(c.request.options & kMemorySource) && c.request.source) add_ref(&const_cast<File*>(static_cast<const File*>(c.request.source))->h);
      if ((c.request.options & kPageDestination) && c.request.destination) {
        const auto* pages = static_cast<const uint64_t*>(c.request.destination);
        c.pages = std::make_shared<std::vector<uint64_t>>(pages, pages + (((c.request.page_offset & 0xFFFF) + c.request.destination_size + 0xFFFF) >> 16));
        c.request.destination = c.pages->data();
      }
    }
    if (asks::on()) {
      size_t requests = 0, packed = 0, bytes = 0;
      std::string entries;
      for (const Command& c : b.work)
        if (c.is_status) entries += std::format(" {}.{}", c.array->id, c.index);
        else ++requests, packed += c.request.source_size, bytes += c.request.destination_size;
      asks::line("S %lld %lld q%u %u %d %zu %zu %zu%s\n", t0, asks::now(), q->id, uint32_t(GetCurrentThreadId()), int(submit), requests, packed, bytes, entries.c_str());
    }
    pace(b.work, t0);
    q->submitted.push_back(std::move(b));
    if (!q->running) q->running = start = true, add_ref(&q->h);
  }
  if (start) {
    { std::lock_guard g(runners().m); runners().ready.push_back(q); }
    runners().wake.notify_one();
  }
  Tally& t = tally();
  std::lock_guard g(t.m);
  t.in_submit += clock_us() - t0;
}

void STDMETHODCALLTYPE queue_enqueue_request(Queue* self, const Request* r) {
  if (!r || self->closed) return;
  title_clock::asked(r->destination_size);  // (GDK_TITLE_CLOCK_LOADS)
  bool half_full;
  {
    std::lock_guard g(self->lock);
    Command c;
    c.request = *r;
    if (self->pending.empty() && asks::on()) asks::line("E %lld q%u %u\n", asks::now(), self->id, uint32_t(GetCurrentThreadId()));
    self->pending.push_back(c);
    half_full = !self->holding && self->pending.size() >= std::max<uint32_t>(self->capacity / 2, 1);
  }
  if (half_full) drain(self, false);
}
void STDMETHODCALLTYPE queue_enqueue_status(Queue* self, StatusArray* array, UINT32 index) {
  if (!array || index >= array->entries.size() || self->closed) return;
  array->entries[index].store(kPending, std::memory_order_release);
  if (asks::on() && index < array->looks.size()) {
    Look& k = array->looks[index];
    k.first = 0, k.last = 0, k.n = 0, k.seen = false;
  }
  add_ref(&array->h);
  std::lock_guard g(self->lock);
  if (self->pending.empty() && asks::on()) asks::line("E %lld q%u %u\n", asks::now(), self->id, uint32_t(GetCurrentThreadId()));
  Command c;
  c.is_status = true, c.array = array, c.index = index;
  self->pending.push_back(c);
}
void STDMETHODCALLTYPE queue_submit(Queue* self) { drain(self); }
void STDMETHODCALLTYPE queue_close(Queue* self) {
  std::lock_guard g(self->lock);
  self->closed = true;
  for (Command& c : self->pending)
    if (c.is_status) release(&c.array->h);
  self->pending.clear();
}
const std::array<Slot, 12> kQueueVtbl = {S(&query_interface), S(&add_ref),    S(&release),     S(&queue_enqueue_request),
                                         S(&queue_enqueue_status), S(&missing<5>), S(&queue_submit), S(&missing<7>),
                                         S(&queue_close),     S(&missing<9>), S(&missing<10>), S(&missing<11>)};

// ---- the factory ---------------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE factory_open_file(Header*, const wchar_t* path, const GUID*, void** out) {
  if (!out || !path) return E_INVALIDARG;
  *out = nullptr;
  const std::wstring host = vfs::map(path);
  HANDLE h = CreateFileW(host.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, parallel_reads() ? FILE_FLAG_OVERLAPPED : FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    const DWORD e = GetLastError();
    log::warn("dstorage: OpenFile({}) failed (error {})", to_utf8(path), e);
    return from_win32(e);
  }
  auto* f = new File{{kFileVtbl.data(), 1, &destroy_file}, h, path};
  if (Reader* const r = reader()) f->direct = r->open(host.c_str());
  static std::atomic<uint32_t> opened{0};
  if (const uint32_t n = ++opened; n <= 512 || (n & (n - 1)) == 0) log::info("dstorage: OpenFile #{} ({})", n, to_utf8(path));
  *out = f;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE factory_create_status_array(Header*, UINT32 capacity, const char* name, const GUID*, void** out) {
  if (!out) return E_INVALIDARG;
  auto* a = new StatusArray{{kStatusVtbl.data(), 1, &destroy_as<StatusArray>}, std::vector<std::atomic<HRESULT>>(capacity)};
  for (auto& e : a->entries) e.store(S_OK);
  static std::atomic<uint32_t> made{0};
  a->id = ++made;
  if (asks::on()) a->looks = std::vector<Look>(capacity);
  if (pace_mib()) a->ready = std::vector<std::atomic<int64_t>>(capacity);
  log::info("dstorage: status array '{}' ({} entries)", text(name), capacity);
  *out = a;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE factory_set_staging(Header*, UINT32 bytes) {
  log::info("dstorage: staging buffer {} MiB (called from {})", bytes >> 20, _ReturnAddress());
  return S_OK;
}
// GDK_DSTORAGE_WATCH=1 (2026-12-08, diagnostics): every 5 s, each queue's commands still pending (enqueued,
// not yet run because no Submit came and the queue is below half full), with request / status counts.
std::mutex g_queues_lock;
std::vector<Queue*> g_queues;
void start_queue_watch() {
  static const bool on = std::getenv("GDK_DSTORAGE_WATCH") != nullptr;
  if (!on) return;
  static std::once_flag once;
  std::call_once(once, [] {
    std::thread([] {
      for (;;) {
        Sleep(5000);
        std::string t;
        size_t total = 0;
        {
          std::lock_guard g(g_queues_lock);
          for (size_t i = 0; i < g_queues.size(); ++i) {
            Queue* q = g_queues[i];
            std::lock_guard ql(q->lock);
            size_t req = 0, st = 0;
            for (const Command& c : q->pending) (c.is_status ? st : req)++;
            total += req + st;
            if (req + st) t += std::format(" [queue {} '{}': {} requests, {} status entries pending]", i, q->name, req, st);
          }
        }
        log::info("dstorage watch: {} requests run so far, {} Submits; {} commands pending{}", g_requests.load(), g_submits.load(), total, t);
      }
    }).detach();
  });
}
HRESULT STDMETHODCALLTYPE factory_create_queue(Header*, const QueueDesc* desc, const GUID*, void** out) {
  if (!out || !desc) return E_INVALIDARG;
  auto* q = new Queue{{kQueueVtbl.data(), 1, &destroy_as<Queue>}};
  {
    std::lock_guard g(g_queues_lock);
    g_queues.push_back(q);  // diagnostics only; queues live for the process here
    q->id = uint32_t(g_queues.size());
  }
  start_queue_watch();
  q->capacity = desc->capacity;
  q->name = text(desc->name);
  log::info("dstorage: queue '{}' (source type {}, capacity {}, priority {}, field 0x{:x})", q->name, desc->source_type,
            desc->capacity, int(desc->priority), desc->unknown);
  *out = q;
  return S_OK;
}
const std::array<Slot, 16> kFactoryVtbl = {S(&query_interface),   S(&add_ref),
                                           S(&add_ref),  // a static object: Release does not free it
                                           S(&missing<3>),        S(&factory_open_file),  S(&factory_create_status_array),
                                           S(&missing<6>),        S(&missing<7>),         S(&factory_set_staging),
                                           S(&missing<9>),        S(&factory_create_queue), S(&missing<11>),
                                           S(&missing<12>),       S(&missing<13>),        S(&missing<14>),
                                           S(&missing<15>)};
Header g_factory{kFactoryVtbl.data(), 1, nullptr};

HRESULT WINAPI DStorageGetFactory(const GUID* riid, void** out) {
  if (!out) return E_POINTER;
  *out = nullptr;
  if (!riid || std::memcmp(riid, &kFactoryIid, sizeof(GUID)) != 0) {
    log::warn("xcrdapi: DStorageGetFactory({}): unknown interface", guid_text(riid));
    return E_NOINTERFACE;
  }
  *out = &g_factory;
  log::info("xcrdapi: DStorageGetFactory -> console factory (called from {})", _ReturnAddress());
  return S_OK;
}

}  // namespace

GDK_HLE_REGISTER { r.add_export("xcrdapi.dll", "DStorageGetFactory", &DStorageGetFactory); };

}  // namespace gdk::hle::xcrdapi
