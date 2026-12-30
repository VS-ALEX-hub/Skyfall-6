// reader.inl: part of xcrdapi.cpp (2026-12-26, speed). The requests of a batch, read before a thread needs them. Until now a helper took a request, read it and unpacked it, and stood still for
// the read: 0.56 ms for 35 KiB in exec348's heaviest ten seconds, as long as the unpacking took (dstorage-bench: 0.33 ms where the file is not cached, 0.06 where it is). Here whoever has the batch sorts
// its requests by their place in the files, joins neighbours into runs and hands them all to the disk, past the file cache; the helpers wait at the port where the finished runs come out, so a thread has
// either work or nothing to do. Who handed them out helps until its batch is done, at its own priority (the helpers run below the title's threads: on a full processor somebody has to get on with it).
// A run is unpacked where its data belongs, without a vector in between.
//   GDK_DSTORAGE_AHEAD=0: request by request, as before.   GDK_DSTORAGE_ROOM_MB (16): memory for what has been read and is not unpacked yet.
struct Room {
  static constexpr size_t kPiece = 64u << 10;
  uint8_t* base = nullptr;
  std::vector<uint8_t> taken;
  size_t from = 0;            // where the next search begins
  std::vector<HANDLE> short_; // threads that found none
  std::mutex m;
  Room() {
    const char* v = std::getenv("GDK_DSTORAGE_ROOM_MB");
    const size_t bytes = size_t(std::clamp(v && *v ? std::atoi(v) : 16, 4, 256)) << 20;
    base = static_cast<uint8_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (base) taken.assign(bytes / kPiece, 0);
  }
  static size_t pieces(size_t bytes) { return (bytes + kPiece - 1) / kPiece; }
  bool fits(size_t bytes) const { return pieces(bytes) <= taken.size() / 4; }
  uint8_t* take(size_t bytes, HANDLE me) {  // null: there is none now; `me` is woken when somebody gives his back
    const size_t n = pieces(bytes);
    std::lock_guard l(m);
    const size_t begin = from + n <= taken.size() ? from : 0;
    for (const auto& [at, end] : {std::pair(begin, taken.size()), std::pair(size_t(0), std::min(begin + n - 1, taken.size()))})
      for (size_t k = at, free = 0; k < end; ++k) {
        free = taken[k] ? 0 : free + 1;
        if (free < n) continue;
        std::fill_n(taken.begin() + ptrdiff_t(k + 1 - n), n, uint8_t(1)), from = k + 1;
        return base + (k + 1 - n) * kPiece;
      }
    if (me) short_.push_back(me);
    return nullptr;
  }
  void give(uint8_t* p, size_t bytes) {
    std::lock_guard l(m);
    std::fill_n(taken.begin() + (p - base) / ptrdiff_t(kPiece), pieces(bytes), uint8_t(0));
    for (const HANDLE h : short_) QueueUserAPC([](ULONG_PTR) {}, h, 0);
    short_.clear();
  }
};
struct Ahead;
struct Run {
  OVERLAPPED ov{};
  Ahead* of = nullptr;
  const File* file = nullptr;    // null: requests that read nothing from a file
  uint64_t at = 0;               // where it begins in the file
  uint64_t bytes = 0;            // whole sectors
  uint8_t* into = nullptr;
  size_t room = 0;               // bytes of the Room; 0: memory of its own
  uint64_t cost = 0;             // what unpacking it takes, in bytes of zlib's output
  std::vector<uint32_t> of_work; // the requests in it
};
struct Ahead {  // the requests [from, to) of one batch
  const std::vector<Command>* work;
  const std::function<void(size_t, HRESULT)>* done;
  HANDLE waits;     // the thread that hands them out
  size_t left = 1;  // (Reader::m) runs that are not unpacked yet, and one for that thread
};
std::atomic<uint64_t> g_runs{0}, g_run_bytes{0};  // since the last 10 s line

// What a request's packed bytes stand for, to where they belong. `readable`: so many bytes behind them may be read.
HRESULT unpack(const Request& r, const uint8_t* src, size_t readable) {
  const uint32_t bc = uint32_t((r.options & kBcpackMask) >> 1);
  const bool paged = r.options & kPageDestination, zipped = r.options & kZlib;
  const auto* const pages = static_cast<const uint64_t*>(r.destination);
  thread_local std::vector<uint8_t> between;  // for pages that do not lie side by side
  const xmem::PagePlace place = paged ? xmem::page_place(pages, r.page_offset & 0xFFFF, r.destination_size) : xmem::PagePlace{static_cast<uint8_t*>(r.destination), nullptr};
  uint8_t* to = place.at;
  const bool staged = !to;
  if (staged) {
    if (between.size() < r.destination_size) between = std::vector<uint8_t>(), between.resize(r.destination_size);
    to = between.data();
  }
  const auto ended = [&](HRESULT hr) {
    if (staged && SUCCEEDED(hr) && !xmem::write_pages(pages, r.page_offset & 0xFFFF, to, r.destination_size)) {
      hr = E_INVALIDARG;
      static std::atomic<uint64_t> lost{0};
      if (const uint64_t k = ++lost; (k & (k - 1)) == 0)
        log::warn("dstorage: a page-destination write failed (unknown page or host error), #{}: first page {:#x}, {} bytes at +{:#x}", k, pages[0], r.destination_size, r.page_offset & 0xFFFF);
    }
    if (between.size() > (1u << 20)) between = std::vector<uint8_t>();  // (each of the threads keeps one)
    if (SUCCEEDED(hr)) g_bytes += zipped || bc ? r.destination_size : r.source_size;
    return hr;
  };
  if (!zipped && !bc) {
    if (r.source_size > r.destination_size) return E_INVALIDARG;
    std::memcpy(to, src, r.source_size);
    if (paged && r.source_size < r.destination_size) std::memset(to + r.source_size, 0, r.destination_size - r.source_size);
    return ended(S_OK);
  }
  const int64_t begun = clock_us();
  if (!bc) {
    const bool ok = zlib_inflate_into({src, r.source_size}, {to, r.destination_size}, readable);
    g_zip_us += clock_us() - begun;
    return ended(ok ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
  }
  std::string why;
  const bcpack::Tables* const tables = bcpack::process_tables(&why);
  if (!tables) return ++g_bcpack_failed, HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
  size_t used = 0;
  const bool ok = bcpack::decode(bc, {src, r.source_size}, {to, r.destination_size}, *tables, &why, &used);
  g_bc_us += clock_us() - begun;
  if (!ok) {
    if (++g_bcpack_failed <= 8) log::warn("dstorage: BCPack (BC{}) request of {} -> {} bytes failed: {}", bc, r.source_size, r.destination_size, why);
    return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
  }
  const uint64_t n = ++g_bcpack_done;
  if ((n & (n - 1)) == 0)
    log::info("dstorage: BCPack requests decoded: {} (latest BC{}, lanes took {} of {} packed bytes -> {} bytes), {} failed", n, bc, used, r.source_size, r.destination_size, g_bcpack_failed.load());
  return ended(S_OK);
}

class Reader {
 public:
  HANDLE port = nullptr;
  Room room;
  std::mutex m;
  static constexpr uint32_t kSector = 4096, kSlack = 64;  // (a multiple of what any disk has)
  static constexpr uint64_t kGap = 16u << 10;             // so much between two requests is read with them
  static constexpr uint64_t kPacked = 512u << 10;         // the most of a run that joins requests
  static constexpr uint64_t kUnpacked = 1u << 20;         // and of what comes out of it: a run is one thread's work, less where a batch is small, so that all of them have some
  static uint64_t cost(const Request& r) { return uint64_t(r.destination_size) * (r.options & kBcpackMask ? 3 : 1); }  // (measured: 400 MiB/s of zlib, 140 of BC1, 110 of BC7)
  const uint64_t threads_;
  // (2026-12-27) The threads run below normal, so that the title's own win while it loads (2026-12-14). But they take a run and then hold it: with the processor full (the title spins while it waits for
  // these very loads) such a thread gets a slice about every four seconds, and the batch waits for it. The first large batch of a start took 5 to 19 s in 9 of 24 runs and 45.6 s in one, after which the
  // title's own watchdog ended the game. So whoever has waited 30 ms for its batch lifts them above normal until it is done. GDK_DSTORAGE_HURRY=0: never; GDK_DSTORAGE_LOW_PRIORITY=0: always normal.
  // (2026-12-29) Above normal is still below the title's job threads, which spin at THREAD_PRIORITY_HIGHEST: in exec404 five batches took 5.0 to 10.6 s "although their threads went first", and a picture stood still as long
  // each time. So a batch that has waited for kLong ms gets its threads as high as those, and the thread that waits for it with them (it unpacks, too, at normal priority): all of them share the processor then. Also where the
  // threads run at normal priority (GDK_DSTORAGE_LOW_PRIORITY=0, as the game is played), which had no help at all. GDK_DSTORAGE_HURRY=1: as before that.
  static constexpr uint64_t kLong = 100;
  static int hurries() {
    static const int n = [] { const char* v = std::getenv("GDK_DSTORAGE_HURRY"); return v && *v == '0' ? 0 : v && *v == '1' ? 1 : 2; }();
    return n;
  }
  const int usual_;  // the threads' own priority
  std::vector<HANDLE> hands_;
  std::mutex haste_lock_;
  unsigned hurried_[2] = {};  // (haste_lock_) batches that wait like that: 30 ms, kLong ms
  void hurry(bool begin, bool very) {
    const HeldFirst first;
    std::lock_guard g(haste_lock_);
    const auto level = [&] { return hurried_[1] ? THREAD_PRIORITY_HIGHEST : hurried_[0] ? THREAD_PRIORITY_ABOVE_NORMAL : usual_; };
    const int before = level();
    begin ? ++hurried_[very] : --hurried_[very];
    if (const int now = level(); now != before) for (const HANDLE h : hands_) SetThreadPriority(h, now);
  }
  struct Haste {
    Reader& r;
    const bool can = !r.hands_.empty();
    const uint64_t since = GetTickCount64();
    bool on = false, very = false;
    int mine = 0;  // this thread's own priority
    void wait(DWORD longest) {  // one look at the port, as help(longest)
      r.help(can && !on ? std::min<DWORD>(longest, 30) : can && !very && hurries() > 1 ? std::min<DWORD>(longest, DWORD(kLong)) : longest);
      if (!can || very) return;
      const uint64_t waited = GetTickCount64() - since;
      static std::atomic<uint64_t> n{0}, longer{0};
      if (!on && waited >= 30) {
        on = true, r.hurry(true, false);
        if (const uint64_t k = ++n; (k & (k - 1)) == 0) log::info("dstorage: a batch waits for its threads: they go first until it is done (#{})", k);
      }
      if (hurries() < 2 || waited < kLong) return;
      very = true, r.hurry(true, true);
      if (mine = GetThreadPriority(GetCurrentThread()); mine < THREAD_PRIORITY_HIGHEST) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
      if (const uint64_t k = ++longer; (k & (k - 1)) == 0) log::info("dstorage: a batch waits for {} ms: its threads go as high as the title's job threads until it is done (#{})", waited, k);
    }
    ~Haste() {
      if (very) {
        r.hurry(false, true);
        if (mine < THREAD_PRIORITY_HIGHEST) SetThreadPriority(GetCurrentThread(), mine);
      }
      if (!on) return;
      r.hurry(false, false);
      if (const uint64_t took = GetTickCount64() - since; took >= 1000) log::warn("dstorage: a batch took {} ms although its threads went first", took);
    }
  };

  Reader(unsigned threads, bool low) : threads_(threads), usual_(low ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL) {
    port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
    if (!port || !room.base) { if (port) CloseHandle(port), port = nullptr; return; }
    for (unsigned k = 0; k < threads; ++k) {
      std::thread t([this] { for (;;) help(INFINITE); });
      if (low) SetThreadPriority(t.native_handle(), THREAD_PRIORITY_BELOW_NORMAL);
      SetThreadDescription(t.native_handle(), L"unpacks");
      if (HANDLE h = nullptr; (low ? hurries() > 0 : hurries() > 1) && DuplicateHandle(GetCurrentProcess(), t.native_handle(), GetCurrentProcess(), &h, THREAD_SET_INFORMATION, FALSE, 0)) hands_.push_back(h);
      t.detach();
    }
  }
  // A handle of the file that goes past the cache, its reads coming out at the port. INVALID_HANDLE_VALUE: there is none, the file is read as before.
  HANDLE open(const wchar_t* path) const {
    if (!port) return INVALID_HANDLE_VALUE;
    const HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_NO_BUFFERING, nullptr);
    if (h != INVALID_HANDLE_VALUE && !CreateIoCompletionPort(h, port, 0, 0)) return CloseHandle(h), INVALID_HANDLE_VALUE;
    return h;
  }
  // The requests [from, to) of `work`; back when `done` was told of each.
  void run(const std::vector<Command>& work, size_t from, size_t to, const std::function<void(size_t, HRESULT)>& done) {
    static thread_local const HANDLE me = [] {
      HANDLE h = nullptr;
      return DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, THREAD_SET_CONTEXT, FALSE, 0) ? h : HANDLE(nullptr);
    }();
    Ahead a{&work, &done, me};
    Haste haste{*this};
    static thread_local std::vector<uint32_t> disk;
    disk.clear();
    std::unique_ptr<Run> other;  // what comes from memory, or is refused
    const auto post = [&](std::unique_ptr<Run> r) {
      r->of = &a, one_more(a);
      Run* const p = r.release();
      if (!PostQueuedCompletionStatus(port, 0, 0, &p->ov)) finish(p, 0, 0);
    };
    uint64_t much = 0, all = 0;
    for (size_t i = from; i < to; ++i) all += work[i].is_status ? 0 : cost(work[i].request);
    const uint64_t share = std::clamp<uint64_t>(all / (2 * threads_), 128u << 10, kUnpacked);
    for (size_t i = from; i < to; ++i) {
      if (work[i].is_status) continue;
      const Request& r = work[i].request;
      const auto* const f = r.options & kMemorySource ? nullptr : static_cast<const File*>(r.source);
      if (f && f->direct != INVALID_HANDLE_VALUE && r.destination && r.source_size && !(r.options & ~kKnownOptions) && !((r.options & kZlib) && (r.options & kBcpackMask))) { disk.push_back(uint32_t(i)); continue; }
      if (!other) other = std::make_unique<Run>(), much = 0;
      other->of_work.push_back(uint32_t(i)), much += cost(r);
      if (much >= share) post(std::move(other));
    }
    if (other) post(std::move(other));
    std::sort(disk.begin(), disk.end(), [&](uint32_t x, uint32_t y) {
      const Request &p = work[x].request, &q = work[y].request;
      return p.source != q.source ? p.source < q.source : p.offset < q.offset;
    });
    static thread_local std::vector<std::unique_ptr<Run>> runs;
    runs.clear();
    for (size_t k = 0; k < disk.size();) {
      auto& r = runs.emplace_back(std::make_unique<Run>());
      const Request& first = work[disk[k]].request;
      r->file = static_cast<const File*>(first.source);
      uint64_t end = first.offset;
      for (; k < disk.size(); ++k) {
        const Request& q = work[disk[k]].request;
        const uint64_t last = std::max(end, q.offset + q.source_size);
        if (!r->of_work.empty() && (q.source != first.source || q.offset > end + kGap || last - first.offset > kPacked || r->cost + cost(q) > share)) break;
        r->of_work.push_back(disk[k]), end = last, r->cost += cost(q);
      }
      r->at = first.offset & ~uint64_t(kSector - 1);
      r->bytes = ((end + kSector - 1) & ~uint64_t(kSector - 1)) - r->at;
    }
    // Requests that keep a thread busy for long go first: begun last they would be what the batch waits for. The rest as it lies in the files.
    std::stable_sort(runs.begin(), runs.end(), [&](const auto& x, const auto& y) { return (x->cost > 2 * share ? x->cost : 0) > (y->cost > 2 * share ? y->cost : 0); });
    for (auto& r : runs) {
      const auto refuse = [&](HRESULT hr) { for (const uint32_t i : r->of_work) done(i, hr); };
      if (r->bytes > 0x7FFFF000u) { refuse(E_INVALIDARG); continue; }  // (no such thing)
      if (room.fits(r->bytes + kSlack)) {
        while (!(r->into = room.take(r->bytes + kSlack, me))) haste.wait(me ? INFINITE : 5);  // (unpacking makes some)
        r->room = r->bytes + kSlack;
      } else {
        r->into = static_cast<uint8_t*>(VirtualAlloc(nullptr, r->bytes + kSlack, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      }
      if (!r->into) { refuse(E_OUTOFMEMORY); continue; }
      r->ov.Offset = DWORD(r->at), r->ov.OffsetHigh = DWORD(r->at >> 32);
      r->of = &a, one_more(a);
      ++g_runs, g_run_bytes += r->bytes;
      Run* const p = r.release();
      if (!ReadFile(p->file->direct, p->into, DWORD(p->bytes), nullptr, &p->ov))
        if (const DWORD e = GetLastError(); e != ERROR_IO_PENDING) finish(p, 0, e);  // (it does not come out at the port then)
    }
    runs.clear();
    for (bool mine = true;; mine = false) {
      {
        std::lock_guard l(m);
        if (!(mine ? --a.left : a.left)) return;
      }
      haste.wait(me ? INFINITE : 5);
    }
  }

 private:
  void one_more(Ahead& a) { std::lock_guard l(m); ++a.left; }
  // The next run that has been read, whosever it is; back without one when the last of this thread's batch is done.
  void help(DWORD ms) {
    OVERLAPPED_ENTRY e{};
    ULONG n = 0;
    if (GetQueuedCompletionStatusEx(port, &e, 1, &n, ms, TRUE) && n && e.lpOverlapped)
      finish(CONTAINING_RECORD(e.lpOverlapped, Run, ov), e.dwNumberOfBytesTransferred, DWORD(e.lpOverlapped->Internal));
  }
  template <class F>
  static HRESULT within(const F& f) {
    try {
      return f();
    } catch (const std::bad_alloc&) {
      return E_OUTOFMEMORY;
    }
  }
  void finish(Run* p, DWORD got, DWORD error) {
    const std::unique_ptr<Run> r(p);
    Ahead& a = *r->of;
    if (!r->file) {
      for (const uint32_t i : r->of_work) (*a.done)(i, within([&] { return run_request((*a.work)[i].request); }));
    } else {
      if (error) {
        static std::atomic<uint64_t> n{0};
        if (const uint64_t k = ++n; (k & (k - 1)) == 0) log::warn("dstorage: a read of {} bytes at {} failed, error {:#x} (#{}): its requests are read one by one", r->bytes, r->at, error, k);
      }
      for (const uint32_t i : r->of_work) {
        const Request& q = (*a.work)[i].request;
        const uint64_t at = q.offset - r->at;
        if (error || at + q.source_size > got) {  // also at the end of a file: the old way says what is wrong
          (*a.done)(i, within([&] { return run_request(q); }));
          continue;
        }
        ++g_requests;
        (*a.done)(i, within([&] { return unpack(q, r->into + at, size_t(r->bytes - at - q.source_size) + kSlack); }));
      }
      if (r->room) room.give(r->into, r->room);
      else VirtualFree(r->into, 0, MEM_RELEASE);
    }
    std::lock_guard l(m);  // (`a` may be gone as soon as this is given back)
    if (!--a.left && a.waits) QueueUserAPC([](ULONG_PTR) {}, a.waits, 0);  // (ends its wait at the port, now or the next one)
  }
};
Reader* reader() {
  static Reader* const r = [] {
    const auto off = [](const char* name) { const char* v = std::getenv(name); return v && *v == '0'; };
    const auto on = [](const char* name) { const char* v = std::getenv(name); return v && *v; };
    if (off("GDK_DSTORAGE_AHEAD") || off("GDK_DSTORAGE_PARALLEL") || off("GDK_DSTORAGE_EARLY") || off("GDK_DSTORAGE_ASYNC")) return static_cast<Reader*>(nullptr);
    if (on("GDK_DSTORAGE_LOG_DEST") || on("GDK_BCPACK_DUMP") || vmhist::enabled()) return static_cast<Reader*>(nullptr);  // (diagnosis that hangs on run_request)
    const char* const v = std::getenv("GDK_DSTORAGE_THREADS");
    const unsigned n = v && *v ? unsigned(std::min(16, std::max(1, std::atoi(v)))) : 8u;
    auto* const made = new Reader(n, !off("GDK_DSTORAGE_LOW_PRIORITY"));  // (never destroyed: its threads end with the process)
    if (!made->port) return static_cast<Reader*>(nullptr);
    log::info("dstorage: reading ahead of {} threads that unpack, {} MiB of room (GDK_DSTORAGE_AHEAD)", n, made->room.taken.size() * Room::kPiece >> 20);
    return made;
  }();
  return r;
}
