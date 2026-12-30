// dstorage_bench.inl: part of selftest_dstorage.cpp (2026-12-26). `gdkcompat dstorage-bench <asks.txt> <package> [<MiB>]`: the heaviest batches a run really asked for (GDK_DSTORAGE_ASKS=1
// writes them), out of the title's own files. The parts by themselves, on one thread and on eight, as they were before 2026-12-26 and now; then the batches through the shim's own methods, every byte
// compared with what the old way makes of it. The switches (GDK_DSTORAGE_AHEAD=0, GDK_INFLATE_INTO=0, GDK_BCPACK_WIDE=0) hold here too: the last part shows them. "Cold": the files' cached pages are let go
// first (a handle past the cache does that while nobody else has the file open). GDK_BENCH_FROM=<second of the day>: not the heaviest batches but those from that moment on, as they came.
namespace {
double processor_time() {  // of this process, without the thread that asks: it only waits
  const auto of = [](const FILETIME& k, const FILETIME& u) { return (double(k.dwHighDateTime) + double(u.dwHighDateTime)) * 429.4967296 + (double(k.dwLowDateTime) + double(u.dwLowDateTime)) * 1e-7; };
  FILETIME a, b, k, u, tk, tu;
  if (!GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u) || !GetThreadTimes(GetCurrentThread(), &a, &b, &tk, &tu)) return 0;
  return of(k, u) - of(tk, tu);
}
double bench_now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
struct Ask {
  int file = 0;
  uint32_t batch = 0, packed = 0, size = 0, pages = 0;  // pages: how many, 0 for an address
  bool in_a_row = true;
  uint64_t offset = 0, options = 0;
  const uint8_t* bytes = nullptr;  // the packed ones
};
struct Asked {
  std::map<int, std::wstring> files;
  std::vector<Ask> all;  // of the chosen batches, in order
  std::vector<std::unique_ptr<uint8_t[]>> memory;
  uint32_t batches = 0;
};
bool read_asks(const wchar_t* path, double mib, Asked& a) {
  std::FILE* const f = _wfopen(path, L"rb");
  if (!f) return false;
  std::vector<char> line(1 << 17);
  std::vector<Ask> every;
  std::vector<double> weight, of_bc;
  std::string last;
  const char* const moment = std::getenv("GDK_BENCH_FROM");
  const double since = moment && *moment ? std::atof(moment) : -1.0;
  while (std::fgets(line.data(), int(line.size()), f)) {
    const char* const l = line.data();
    if (l[0] == 'F' && l[1] == ' ') {
      char* e = nullptr;
      const int n = int(std::strtol(l + 2, &e, 10));
      std::string p(e + 1);
      while (!p.empty() && (p.back() == '\n' || p.back() == '\r')) p.pop_back();
      a.files[n] = to_wide(p);
      continue;
    }
    if (l[0] < '0' || l[0] > '9') continue;
    char day[32], begun[32], done[32], from[32], kind[8];
    unsigned long long offset = 0, options = 0;
    unsigned packed = 0, size = 0;
    int at = 0;
    if (std::sscanf(l, "%31s %31s %31s %31s %llu %u %u %llx %7s%n", day, begun, done, from, &offset, &packed, &size, &options, kind, &at) != 9) continue;
    if (const std::string key = std::string(day) + " " + begun + " " + done; key != last) last = key, weight.push_back(0), of_bc.push_back(0);
    if (from[0] == 'M' || !packed || !size || std::atof(day) < since) continue;
    Ask x;
    x.file = std::atoi(from), x.batch = uint32_t(weight.size() - 1), x.packed = packed, x.size = size, x.offset = offset, x.options = options;
    if (kind[0] == 'P') {
      uint64_t before = 0;
      for (const char* p = l + at; *p;) {
        char* e = nullptr;
        const uint64_t v = std::strtoull(p, &e, 16);
        if (e == p) break;
        if (x.pages && v != before + 16) x.in_a_row = false;
        before = v, ++x.pages, p = e;
      }
    }
    weight.back() += size, of_bc.back() += options >> 1 & 15 ? size : 0;
    every.push_back(x);
  }
  std::fclose(f);
  std::vector<uint8_t> take(weight.size(), 0);
  for (const auto& [by, most] : {std::pair(&weight, mib), std::pair(&of_bc, mib / 4)}) {  // the heaviest, and the heaviest of BCPack
    std::vector<uint32_t> order(weight.size());
    for (uint32_t k = 0; k < order.size(); ++k) order[k] = k;
    if (since >= 0 && by == &of_bc) continue;
    if (since < 0) std::stable_sort(order.begin(), order.end(), [&, w = by](uint32_t x, uint32_t y) { return (*w)[x] > (*w)[y]; });
    double sum = 0;
    for (const uint32_t k : order) {
      if (sum >= most * 1048576) break;
      if ((*by)[k] <= 0) continue;
      if (!take[k]) take[k] = 1, sum += (*by)[k];
    }
  }
  for (const Ask& x : every) if (take[x.batch]) a.all.push_back(x);
  a.batches = uint32_t(std::count(take.begin(), take.end(), 1));
  return !a.all.empty();
}
template <class F>
double on_threads(int threads, size_t n, const F& one) {  // seconds
  std::atomic<size_t> next{0};
  const auto body = [&] { for (size_t i; (i = next.fetch_add(1)) < n;) one(i); };
  const double t0 = bench_now();
  std::vector<std::thread> t;
  for (int k = 1; k < threads; ++k) t.emplace_back(body);
  body();
  for (auto& x : t) x.join();
  return bench_now() - t0;
}
bool as_before(const Ask& x, std::vector<uint8_t>& out) {
  const uint32_t bc = uint32_t(x.options >> 1 & 15);
  out.resize(x.size);
  if (bc) {
    std::string why;
    const auto* const t = hle::bcpack::process_tables(&why);
    return t && !(x.options & 1) && hle::bcpack::decode_as_before(bc, {x.bytes, x.packed}, out, *t, &why);
  }
  if (!(x.options & 1)) return std::memcpy(out.data(), x.bytes, std::min(x.packed, x.size)), x.packed <= x.size;
  const auto r = zlib_inflate({x.bytes, x.packed}, x.size);
  if (!r || r->bytes.size() != x.size) return false;
  std::memcpy(out.data(), r->bytes.data(), x.size);
  return true;
}
}  // namespace

int dstorage_bench(const wchar_t* asks, const wchar_t* package, double mib) {
  hle::vfs::set_package_root(package);
  Asked a;
  if (!read_asks(asks, mib, a)) return std::printf("nothing to do in %ls\n", asks), 1;
  double packed = 0, size = 0;
  for (const Ask& x : a.all) packed += x.packed, size += x.size;
  std::printf("%u batches, %zu requests, %.0f MiB, packed %.0f MiB\n", a.batches, a.all.size(), size / 1048576, packed / 1048576);
  const auto cold = [&] {
    for (const auto& [k, path] : a.files) {
      const HANDLE h = CreateFileW(hle::vfs::map(path.c_str()).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr);
      if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
  };
  for (Ask& x : a.all) {
    a.memory.push_back(std::make_unique_for_overwrite<uint8_t[]>(size_t(x.packed) + 64));
    x.bytes = a.memory.back().get(), std::memset(a.memory.back().get() + x.packed, 0, 64);
  }
  // ---- reading, a request at a time as the loader's threads did it
  for (const int threads : {1, 8})
    for (const bool first : {true, false}) {
      if (first) cold();
      std::map<int, HANDLE> h;
      for (const Ask& x : a.all)
        if (!h.contains(x.file)) h[x.file] = CreateFileW(hle::vfs::map(a.files[x.file].c_str()).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
      std::atomic<size_t> failed{0};
      std::atomic<int64_t> us{0};
      const double t = on_threads(threads, a.all.size(), [&](size_t i) {
        thread_local const HANDLE e = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const Ask& x = a.all[i];
        OVERLAPPED ov{};
        ov.Offset = DWORD(x.offset), ov.OffsetHigh = DWORD(x.offset >> 32), ov.hEvent = e;
        DWORD got = 0;
        const double t0 = bench_now();
        const HANDLE f = h.find(x.file)->second;
        if ((!ReadFile(f, const_cast<uint8_t*>(x.bytes), x.packed, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) || !GetOverlappedResult(f, &ov, &got, TRUE) || got != x.packed) ++failed;
        us += int64_t((bench_now() - t0) * 1e6);
      });
      for (const auto& [k, f] : h) CloseHandle(f);
      std::printf("reading, a request at a time, %d thread(s), %s: %6.0f MiB/s, %5.0f a thread%s\n", threads, first ? "cold" : "warm", packed / 1048576 / t, packed / 1048576 / (double(us) / 1e6), failed ? "  FAILED" : "");
      if (failed) return 1;
    }
  // ---- unpacking and placing, from memory
  const auto part = [&](const char* name, const auto& wanted, const auto& before, const auto& now) {
    std::vector<const Ask*> v;
    double out = 0;
    uint32_t most = 0;
    for (const Ask& x : a.all) if (wanted(x)) v.push_back(&x), out += x.size, most = std::max(most, x.size);
    if (v.empty()) return;
    std::printf("%-22s %6zu requests, %6.1f MiB:", name, v.size(), out / 1048576);
    for (const int threads : {1, 8}) {
      double best[2] = {1e9, 1e9};
      std::atomic<size_t> failed{0};
      for (int round = 0; round < 2; ++round)
        for (int way = 0; way < 2; ++way)
          best[way] = std::min(best[way], on_threads(threads, v.size(), [&](size_t i) {
            thread_local std::vector<uint8_t> place;
            if (place.size() < most) place.resize(most);
            if (!(way ? now(*v[i], place) : before(*v[i], place))) ++failed;
          }));
      std::printf("  %d thread(s) %6.0f MiB/s before, %6.0f now (%.1f times)%s", threads, out / 1048576 / best[0], out / 1048576 / best[1], best[0] / best[1], failed ? " FAILED" : "");
    }
    std::printf("\n");
  };
  part("zlib", [](const Ask& x) { return (x.options & 1) && !(x.options >> 1 & 15); },
       [](const Ask& x, std::vector<uint8_t>& to) {
         const auto r = zlib_inflate({x.bytes, x.packed}, x.size);
         return r && r->bytes.size() == x.size && std::memcpy(to.data(), r->bytes.data(), x.size);
       },
       [](const Ask& x, std::vector<uint8_t>& to) { return zlib_inflate_into({x.bytes, x.packed}, {to.data(), x.size}, 64); });
  std::string why;
  if (const auto* const t = hle::bcpack::process_tables(&why))
    for (const uint32_t bc : {1u, 3u, 4u, 5u, 6u, 7u})
      part(std::format("BCPack, BC{}", bc).c_str(), [bc](const Ask& x) { return (x.options >> 1 & 15) == bc && !(x.options & 1); },
           [t, bc](const Ask& x, std::vector<uint8_t>& to) { std::string w; return hle::bcpack::decode_as_before(bc, {x.bytes, x.packed}, {to.data(), x.size}, *t, &w); },
           [t, bc](const Ask& x, std::vector<uint8_t>& to) { std::string w; return hle::bcpack::decode(bc, {x.bytes, x.packed}, {to.data(), x.size}, *t, &w); });
  else
    std::printf("no BCPack: %s\n", why.c_str());
  // ---- all of it: the batches through the shim, one after the other
  const hle::ShimModule *m = hle::ShimRegistry::instance().find("xcrdapi.dll"), *mem = hle::ShimRegistry::instance().find("xmem.dll");
  using GetFactory = HRESULT(WINAPI*)(const GUID*, void**);
  using Allocate = BOOL(WINAPI*)(ULONG64, SIZE_T*, ULONG_PTR*);
  const GUID iid = {0x62959d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae}};
  void* factory = nullptr;
  if (!m || !mem || reinterpret_cast<GetFactory>(m->exports.at("DStorageGetFactory"))(&iid, &factory) != S_OK) return 1;
  std::vector<std::pair<size_t, size_t>> batches;  // [from, to) of a.all
  for (size_t i = 0; i < a.all.size(); ++i)
    if (!i || a.all[i].batch != a.all[i - 1].batch) batches.push_back({i, i + 1});
    else batches.back().second = i + 1;
  size_t most_pages = 0, most_bytes = 0;
  for (const auto& [from, to] : batches) {
    size_t p = 0, b = 0, whole = 0;
    for (size_t i = from; i < to; ++i) {
      if (a.all[i].pages) p += 2 * ((size_t(a.all[i].size) + 65535) / 65536) + 1; else b += (size_t(a.all[i].size) + 63) & ~size_t(63);
      whole += (size_t(a.all[i].packed) + 63) & ~size_t(63);
    }
    b = std::max(b, whole);
    most_pages = std::max(most_pages, p), most_bytes = std::max(most_bytes, b);
  }
  std::vector<ULONG_PTR> frames(most_pages + 1);
  SIZE_T n_frames = frames.size();
  if (!reinterpret_cast<Allocate>(mem->exports.at("XMemAllocatePhysicalPages"))(0, &n_frames, frames.data()) || n_frames != frames.size()) return std::printf("no pages\n"), 1;
  uint8_t* const place = static_cast<uint8_t*>(VirtualAlloc(nullptr, most_bytes + 64, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  void *array = nullptr, *queue = nullptr;
  slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32, const char*, const GUID*, void**)>(factory, 5)(factory, 1, "bench", nullptr, &array);
  QueueDesc wide{0, 65535, 0, "bench", 1};
  slot<HRESULT(STDMETHODCALLTYPE*)(void*, const QueueDesc*, const GUID*, void**)>(factory, 10)(factory, &wide, nullptr, &queue);
  if (!place || !array || !queue) return 1;
  // Placing: what unpacking into a vector and copying from there took, against finding the place.
  {
    std::vector<std::vector<uint64_t>> lists;
    std::vector<const Ask*> v;
    double bytes = 0;
    size_t at = 0;  // (one after the other, so that the pages are in no cache)
    for (const Ask& x : a.all) {
      if (!x.pages || !x.in_a_row) continue;
      auto& l = lists.emplace_back();
      const size_t need = (size_t(x.size) + 65535) / 65536;
      if (at + need > frames.size()) at = 0;
      for (size_t k = 0; k < need; ++k) l.push_back(frames[at++]);
      v.push_back(&x), bytes += x.size;
    }
    const std::vector<uint8_t> from(frames.size() * 65536 < (64u << 20) ? frames.size() * 65536 : 64u << 20, 1);
    if (!v.empty()) {
      const double copied = on_threads(1, v.size(), [&](size_t i) { (void)hle::xmem::write_pages(lists[i].data(), 0, from.data(), std::min<size_t>(v[i]->size, from.size())); });
      const double found = on_threads(1, v.size(), [&](size_t i) { (void)hle::xmem::page_place(lists[i].data(), 0, v[i]->size); });
      std::printf("placing into pages     %6zu requests, %6.1f MiB:  1 thread(s) %6.0f MiB/s before (a copy), now %.2f us a request to find the place\n", v.size(), bytes / 1048576, bytes / 1048576 / copied, found * 1e6 / double(v.size()));
    }
  }
  size_t wrong = 0, checked = 0;
  for (const int pass : {0, 1, 2}) {  // the reading alone (each request as raw bytes); all of it, cold and warm
    const bool raw = pass == 0, first = pass < 2;
    if (first) cold();
    std::map<int, void*> files;
    for (const Ask& x : a.all)
      if (void*& f = files[x.file]; !f && slot<HRESULT(STDMETHODCALLTYPE*)(void*, const wchar_t*, const GUID*, void**)>(factory, 4)(factory, a.files[x.file].c_str(), nullptr, &f) != S_OK) return std::printf("no file %ls\n", a.files[x.file].c_str()), 1;
    double seconds = 0, longest = 0, burnt = 0;
    for (const auto& [from, to] : batches) {
      std::vector<Request> r(to - from);
      std::vector<std::vector<uint64_t>> lists(to - from);
      size_t page = 0, at = 0;
      for (size_t i = from; i < to; ++i) {
        const Ask& x = a.all[i];
        Request& q = r[i - from];
        q = {raw ? 0 : x.options, nullptr, 0, raw ? x.packed : x.size, files[x.file], x.offset, x.packed, 0, 0, "bench"};
        if (raw) {
          q.destination = place + at, at += (size_t(x.packed) + 63) & ~size_t(63);
        } else if (x.pages) {
          const size_t need = (size_t(x.size) + 65535) / 65536;  // (the run's own offsets into a page are not kept: they begin at its start)
          auto& l = lists[i - from];
          for (size_t k = 0; k < need; ++k) l.push_back(frames[page + (x.in_a_row ? k : 2 * k)]);
          page += (x.in_a_row ? need : 2 * need) + 1, q.destination = l.data();
        } else {
          q.destination = place + at, at += (size_t(x.size) + 63) & ~size_t(63);
        }
      }
      for (const Request& q : r) slot<void(STDMETHODCALLTYPE*)(void*, const Request*)>(queue, 3)(queue, &q);
      slot<void(STDMETHODCALLTYPE*)(void*, void*, UINT32)>(queue, 4)(queue, array, 0);
      const double p0 = processor_time(), t0 = bench_now();
      slot<void(STDMETHODCALLTYPE*)(void*)>(queue, 6)(queue);
      while (!slot<bool(STDMETHODCALLTYPE*)(void*, UINT32)>(array, 3)(array, 0)) Sleep(0);
      const double t = bench_now() - t0;
      seconds += t, longest = std::max(longest, t), burnt += processor_time() - p0;
      if (FAILED(slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32)>(array, 4)(array, 0))) ++wrong;
      if (pass == 2) continue;
      std::atomic<size_t> bad{0};
      on_threads(8, to - from, [&](size_t k) {
        thread_local std::vector<uint8_t> want, got;
        const Ask& x = a.all[from + k];
        const uint8_t* have = static_cast<const uint8_t*>(r[k].destination);
        if (raw) { bad += std::memcmp(x.bytes, have, x.packed) != 0; return; }
        if (!as_before(x, want)) { ++bad; return; }
        const size_t n = (x.options & 1) || (x.options >> 1 & 15) ? x.size : x.packed;
        if (x.pages) {
          got.resize(x.size), have = got.data();
          for (size_t p = 0; p < lists[k].size(); ++p)
            if (!hle::xmem::read_physical(lists[k][p] * 4096, got.data() + p * 65536, std::min<size_t>(65536, x.size - p * 65536))) ++bad;
        }
        if (std::memcmp(want.data(), have, n)) ++bad;
      });
      wrong += bad, checked += raw ? 0 : to - from;
      if (raw && bad) std::printf("%zu requests read wrong\n", bad.load());
    }
    if (raw)
      std::printf("reading, the batches as raw requests, cold: %6.0f MiB/s; %.2f s of processor time\n", packed / 1048576 / seconds, burnt);
    else
      std::printf("all of it, %zu batches one after the other, %s: %6.0f MiB/s (packed %5.0f), %.3f s, the longest %.0f ms; %.2f s of processor time, %.2f ms a MiB\n", batches.size(), first ? "cold" : "warm",
                  size / 1048576 / seconds, packed / 1048576 / seconds, seconds, longest * 1e3, burnt, burnt * 1e3 / (size / 1048576));
    for (const auto& [k, f] : files) slot<ULONG(STDMETHODCALLTYPE*)(void*)>(f, 2)(f);
  }
  std::printf("%zu of %zu requests as the old way has them, byte for byte\n", checked - std::min(checked, wrong), checked);
  return wrong ? 1 : 0;
}
