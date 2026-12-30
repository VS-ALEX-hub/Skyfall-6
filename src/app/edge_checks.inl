// edge_checks.inl: part of selftest_dstorage.cpp (2026-12-26, exec349). What lies beside a destination belongs to somebody else, who may be writing there at this moment: 32 bytes on both sides of
// each are counted up by another thread while the loads run, so that a store that goes over the edge, or puts back what it has read there, shows as a count that went backwards. Addresses and pages, any
// alignment, raw and zlib. And the crash report's list of loads (hle/diag_loads.h) names each destination, and nothing beside it.
void edge_checks(void* factory) {
  constexpr size_t kLoads = 48, kEdge = 32;
  Packer p{std::mt19937(349)};
  struct One { std::vector<uint8_t> plain; uint64_t at = 0; uint32_t packed = 0; bool zlib = false, paged = false; uint8_t* place = nullptr; uint64_t list[2] = {}; uint64_t off = 0; };
  std::vector<One> v(kLoads);
  const auto path = std::filesystem::temp_directory_path() / L"gdkcompat_dstorage_edges.bin";
  {
    std::ofstream f(path, std::ios::binary);
    uint64_t at = 0;
    for (size_t k = 0; k < kLoads; ++k) {
      do p.stream(1 + p.r() % 3, k % 4 ? 3000 : 20000); while (p.plain.empty() || p.plain.size() > 60000);
      v[k].plain = p.plain, v[k].zlib = k % 3 != 0, v[k].at = at;
      const auto& bytes = v[k].zlib ? p.packed : p.plain;
      f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
      v[k].packed = uint32_t(bytes.size()), at += bytes.size();
    }
  }
  const hle::ShimModule* const x = hle::ShimRegistry::instance().find("xmem.dll");
  using Allocate = BOOL(WINAPI*)(ULONG64, SIZE_T*, ULONG_PTR*);
  ULONG_PTR pages[2 * kLoads] = {};
  SIZE_T count = std::size(pages);
  void *file = nullptr, *status = nullptr, *queue = nullptr;
  slot<HRESULT(STDMETHODCALLTYPE*)(void*, const wchar_t*, const GUID*, void**)>(factory, 4)(factory, path.c_str(), nullptr, &file);
  slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32, const char*, const GUID*, void**)>(factory, 5)(factory, 1, "test edges", nullptr, &status);
  QueueDesc desc{0, 256, 0, "test edges", 1};
  slot<HRESULT(STDMETHODCALLTYPE*)(void*, const QueueDesc*, const GUID*, void**)>(factory, 10)(factory, &desc, nullptr, &queue);
  if (!x || !file || !status || !queue || !reinterpret_cast<Allocate>(x->exports.at("XMemAllocatePhysicalPages"))(0, &count, pages) || count != std::size(pages)) return expect(false, "edges: nothing to test with");
  static uint8_t room[kLoads * 61000];
  size_t used = kEdge;
  std::vector<uint8_t*> edges;
  for (size_t k = 0; k < kLoads; ++k) {
    One& o = v[k];
    o.paged = k % 2;
    if (o.paged) {
      o.list[0] = pages[2 * k], o.list[1] = pages[2 * k + 1], o.off = kEdge + p.r() % 60000;
      const auto whole = hle::xmem::page_place(o.list, 0, 131072);  // (pages of one call lie side by side)
      if (!whole.at) return expect(false, "edges: the pages do not lie side by side");
      o.place = whole.at + o.off;
    } else {
      used += p.r() % 16, o.place = room + used, used += o.plain.size() + 2 * kEdge;
    }
    edges.push_back(o.place - kEdge), edges.push_back(o.place + o.plain.size());
  }
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> lost{0}, counted{0};
  for (uint8_t* const e : edges) std::memset(e, 0, kEdge);
  std::thread neighbour([&] {
    for (uint64_t n = 1; !stop; ++n)
      for (uint8_t* const e : edges)
        for (size_t w = 0; w < kEdge; w += 8) {
          volatile uint64_t* const at = reinterpret_cast<volatile uint64_t*>(e + w);
          if (*at != n - 1) ++lost;
          *at = n, ++counted;
        }
  });
  uint32_t wrong = 0, failed = 0;
  constexpr int kRounds = 60;
  for (int round = 0; round < kRounds; ++round) {
    for (One& o : v) {
      std::memset(o.place, 0xEE, o.plain.size());
      Request r{(o.zlib ? 1ull : 0ull) | (o.paged ? 1ull << 21 : 0ull), o.paged ? static_cast<void*>(o.list) : o.place, o.paged ? o.off : 0, uint32_t(o.plain.size()), file, o.at, o.packed, 0, 0, "edges"};
      slot<void(STDMETHODCALLTYPE*)(void*, const Request*)>(queue, 3)(queue, &r);
    }
    slot<void(STDMETHODCALLTYPE*)(void*, void*, UINT32)>(queue, 4)(queue, status, 0);
    slot<void(STDMETHODCALLTYPE*)(void*)>(queue, 6)(queue);
    for (int k = 0; k < 20000 && !slot<bool(STDMETHODCALLTYPE*)(void*, UINT32)>(status, 3)(status, 0); ++k) Sleep(k < 1000 ? 0 : 1);
    failed += slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32)>(status, 4)(status, 0) != S_OK;
    for (const One& o : v) wrong += std::memcmp(o.place, o.plain.data(), o.plain.size()) != 0;
  }
  stop = true, neighbour.join();
  expect(!wrong && !failed && !lost, std::format("{} loads side by side with somebody else's bytes: {} wrong, {} of {} counts beside them lost", kRounds * kLoads, wrong + failed, lost.load(), counted.load()));
  uint32_t named = 0, beside = 0;
  for (const One& o : v) {
    const uint64_t place = o.paged ? hle::vmhist::kPhysical | (o.list[0] * 4096 + o.off) : hle::loads::place_of(uint64_t(reinterpret_cast<uintptr_t>(o.place)));
    named += !hle::loads::into(place, o.plain.size()).starts_with("nothing"), beside += !hle::loads::into(place - kEdge, kEdge).starts_with("nothing");
  }
  expect(named == kLoads && !beside, std::format("the crash report's list names {} of {} destinations, and {} places beside them", named, kLoads, beside));
  slot<void(STDMETHODCALLTYPE*)(void*)>(queue, 8)(queue);
  for (void* const o : {queue, status, file}) slot<ULONG(STDMETHODCALLTYPE*)(void*)>(o, 2)(o);
  std::error_code ec;
  std::filesystem::remove(path, ec);
}
