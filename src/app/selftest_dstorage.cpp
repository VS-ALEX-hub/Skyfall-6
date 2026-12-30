// `gdkcompat selftest-dstorage`: drives the xcrdapi.dll shim through the same method-table
// slots the title uses (no title involved): open a file, create a queue and a status array,
// enqueue raw / zlib / memory-source reads plus a BCPack request that must fail, submit, and
// check the bytes and status results.

#include "app/selftest_dstorage.h"

#include "common/inflate.h"
#include "common/strings.h"
#include "hle/shim_registry.h"
#include "hle/vfs.h"
#include "hle/diag_loads.h"
#include "hle/xcrdapi/bcpack.h"
#include "hle/xmem/xmem.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace gdk::app {
namespace {

int g_fail = 0;
void expect(bool ok, const std::string& what) {
  std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what.c_str());
  if (!ok) ++g_fail;
}

template <class F>
F slot(void* object, int index) {
  return reinterpret_cast<F>((*reinterpret_cast<void***>(object))[index]);
}

struct Request {  // the title's 0x48-byte request
  uint64_t options;
  void* destination;
  uint64_t page_offset;
  uint32_t destination_size;
  const void* source;
  uint64_t offset;
  uint32_t source_size;
  uint32_t intermediate_size;
  uint64_t tag;
  const char* name;
};
struct QueueDesc {
  uint64_t source_type;
  uint16_t capacity;
  int8_t priority;
  const char* name;
  uint64_t unknown;
};

// "hello hello hello hello hello hello!" (36 bytes) as a zlib stream: zlib.compress(text, 9) in
// Python, checked to round-trip.
const uint8_t kZlib[] = {0x78, 0xda, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0xc0,
                         0x47, 0x2a, 0x02, 0x00, 0xf8, 0x8f, 0x0d, 0x3a};
const char kPlain[] = "hello hello hello hello hello hello!";

#include "app/inflate_checks.inl"
#include "app/edge_checks.inl"
}  // namespace

int selftest_dstorage() {
  std::printf("dstorage shim\n");
  const hle::ShimModule* m = hle::ShimRegistry::instance().find("xcrdapi.dll");
  auto it = m ? m->exports.find("DStorageGetFactory") : decltype(m->exports)::const_iterator{};
  if (!m || it == m->exports.end()) {
    std::puts("  [FAIL] xcrdapi.dll!DStorageGetFactory is not registered");
    return 1;
  }
  using GetFactory = HRESULT(WINAPI*)(const GUID*, void**);
  const GUID iid = {0x62959d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae}};
  void* factory = nullptr;
  expect(reinterpret_cast<GetFactory>(it->second)(&iid, &factory) == S_OK && factory, "DStorageGetFactory(console factory iid)");
  const GUID wrong = {1, 2, 3, {4, 5, 6, 7, 8, 9, 10, 11}};
  void* none = nullptr;
  expect(reinterpret_cast<GetFactory>(it->second)(&wrong, &none) == E_NOINTERFACE && !none, "unknown iid -> E_NOINTERFACE");

  // A file: 16 bytes of padding, the zlib stream, then the plain text.
  const auto path = std::filesystem::temp_directory_path() / L"gdkcompat_dstorage_test.bin";
  {
    std::ofstream f(path, std::ios::binary);
    f.write("0123456789abcdef", 16);
    f.write(reinterpret_cast<const char*>(kZlib), sizeof kZlib);
    f.write(kPlain, sizeof kPlain - 1);
  }
  slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32)>(factory, 8)(factory, 32u << 20);
  void* file = nullptr;
  expect(slot<HRESULT(STDMETHODCALLTYPE*)(void*, const wchar_t*, const GUID*, void**)>(factory, 4)(factory, path.c_str(), nullptr,
                                                                                                    &file) == S_OK && file,
         "OpenFile");
  void* missing_file = nullptr;
  expect(FAILED(slot<HRESULT(STDMETHODCALLTYPE*)(void*, const wchar_t*, const GUID*, void**)>(factory, 4)(
             factory, L"Z:\\definitely\\missing.bin", nullptr, &missing_file)),
         "OpenFile on a missing path fails");
  void* array = nullptr;
  expect(slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32, const char*, const GUID*, void**)>(factory, 5)(factory, 4, "test", nullptr,
                                                                                                        &array) == S_OK,
         "CreateStatusArray(4)");
  QueueDesc desc{0, 16, 0, "test queue", 1};
  void* queue = nullptr;
  expect(slot<HRESULT(STDMETHODCALLTYPE*)(void*, const QueueDesc*, const GUID*, void**)>(factory, 10)(factory, &desc, nullptr, &queue) ==
             S_OK,
         "CreateQueue");
  if (!file || !array || !queue) return 1;

  auto enqueue = slot<void(STDMETHODCALLTYPE*)(void*, const Request*)>(queue, 3);
  auto enqueue_status = slot<void(STDMETHODCALLTYPE*)(void*, void*, UINT32)>(queue, 4);
  auto submit = slot<void(STDMETHODCALLTYPE*)(void*)>(queue, 6);
  auto complete = slot<bool(STDMETHODCALLTYPE*)(void*, UINT32)>(array, 3);
  auto result = slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32)>(array, 4);

  char raw[37] = {}, inflated[37] = {}, copied[37] = {}, bc[64] = {};
  const uint32_t n = uint32_t(sizeof kPlain - 1);
  Request r_raw{0, raw, 0, n, file, 16 + sizeof kZlib, n, 0, 0, "raw"};
  Request r_zlib{1, inflated, 0, n, file, 16, uint32_t(sizeof kZlib), 0, 0, "zlib"};
  Request r_mem{1ull << 22, copied, 0, n, kPlain, 0, n, 0, 0, "memory"};
  Request r_bcpack{1ull << 1, bc, 0, 64, file, 0, 16, 0, 0, "bcpack"};
  enqueue(queue, &r_raw);
  enqueue(queue, &r_zlib);
  enqueue(queue, &r_mem);
  enqueue_status(queue, array, 0);
  expect(!complete(array, 0), "status entry pending before Submit");
  enqueue(queue, &r_bcpack);
  enqueue_status(queue, array, 1);
  enqueue_status(queue, array, 2);
  submit(queue);
  for (int k = 0; k < 5000 && !complete(array, 2); ++k) Sleep(1);  // (2026-12-24) a batch runs in the background
  expect(complete(array, 0) && result(array, 0) == S_OK, "status 0: raw, zlib and memory reads succeeded");
  expect(std::memcmp(raw, kPlain, n) == 0, "raw file read");
  expect(std::memcmp(inflated, kPlain, n) == 0, "zlib file read inflated");
  expect(std::memcmp(copied, kPlain, n) == 0, "memory-source read");
  expect(complete(array, 1) && FAILED(result(array, 1)), "status 1: the BCPack request's failure (no tables, or not a BCPack stream)");
  expect(complete(array, 2) && result(array, 2) == S_OK, "status 2: no failure since status 1");
  {  // (2026-12-25) an entry behind every request, all in one batch: each in its turn, with everything in front of it there, a failure in its own entry only
    void *array8 = nullptr, *queue64 = nullptr;
    slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32, const char*, const GUID*, void**)>(factory, 5)(factory, 8, "test 8", nullptr, &array8);
    QueueDesc wide{0, 64, 0, "test queue 64", 1};
    slot<HRESULT(STDMETHODCALLTYPE*)(void*, const QueueDesc*, const GUID*, void**)>(factory, 10)(factory, &wide, nullptr, &queue64);
    if (!array8 || !queue64) return 1;
    static char out[8][37];
    static char bad[8][64];
    bool order = true, data = true, own = true;
    for (int round = 0; round < 200; ++round) {
      std::memset(out, 0, sizeof out);
      for (uint32_t k = 0; k < 8; ++k) {
        Request good{1, out[k], 0, n, file, 16, uint32_t(sizeof kZlib), 0, 0, "zlib"}, broken{1ull << 1, bad[k], 0, 64, file, 0, 16, 0, 0, "bcpack"};
        enqueue(queue64, k % 3 == 2 ? &broken : &good);
        enqueue_status(queue64, array8, k);
      }
      submit(queue64);
      for (uint32_t seen = 0, spins = 0; seen < 8 && spins < 200'000'000; ++spins) {
        if (!complete(array8, seen)) continue;
        own &= SUCCEEDED(result(array8, seen)) == (seen % 3 != 2);
        data &= seen % 3 == 2 || std::memcmp(out[seen], kPlain, n) == 0;
        ++seen, order &= seen < 8 || complete(array8, 0);
      }
      for (uint32_t k = 0; k < 8; ++k) order &= complete(array8, k);
    }
    expect(order, "every entry of the batch is written");
    expect(data, "what an entry stands for is there when it is written");
    expect(own, "a failure is told by the entry behind it, and by no other");
    {  // (2026-12-29) The title's job threads spin at THREAD_PRIORITY_HIGHEST on every hardware thread until their load is there; the threads that load stand below them. exec404: 5.0 to 10.6 s a batch
      const char* const off = std::getenv("GDK_STARVED");
      const unsigned jobs = std::max(2u, std::thread::hardware_concurrency());
      std::atomic<int> round{-1};
      std::atomic<uint32_t> there{0}, at_it{0};
      std::atomic<double> until{0};
      const auto ms = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
      constexpr int kRounds = 6;
      std::vector<std::thread> job;
      for (unsigned k = 0; k < jobs; ++k) {
        job.emplace_back([&] {
          ++there;
          for (int mine = 0; mine < kRounds; ++mine) {
            while (round.load() < mine) Sleep(1);
            for (++at_it; !complete(array8, 7) && ms() < until.load();) YieldProcessor();
            --at_it;
          }
        });
        SetThreadPriority(job.back().native_handle(), THREAD_PRIORITY_HIGHEST);
      }
      const int before = GetThreadPriority(GetCurrentThread());
      while (there.load() < jobs) Sleep(1);  // (a thread that is only being made may wait for one that starves)
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
      double longest = 0;
      for (int i = 0; i < kRounds; ++i) {
        for (uint32_t k = 0; k < 8; ++k) {
          Request good{1, out[k], 0, n, file, 16, uint32_t(sizeof kZlib), 0, 0, "zlib"};
          enqueue(queue64, &good), enqueue_status(queue64, array8, k);
        }
        until = ms() + 5000, round = i;  // (they are pending from here on)
        while (at_it.load() < jobs && ms() < until.load() - 2000) Sleep(1);
        Sleep(20);
        const double from = ms();
        submit(queue64);
        while (!complete(array8, 7) && ms() < from + 3000) Sleep(1);
        longest = std::max(longest, ms() - from);
        for (int k = 0; k < 5000 && !complete(array8, 7); ++k) Sleep(1);
        while (at_it.load()) Sleep(1);
      }
      SetThreadPriority(GetCurrentThread(), before);
      for (std::thread& t : job) t.join();
      expect((off && *off == '0') || longest < 1000, std::format("a batch comes in while {} threads spin above those that load it: {} times, the longest {:.0f} ms", jobs, kRounds, longest));
    }
    slot<void(STDMETHODCALLTYPE*)(void*)>(queue64, 8)(queue64);
    slot<ULONG(STDMETHODCALLTYPE*)(void*)>(queue64, 2)(queue64);
    slot<ULONG(STDMETHODCALLTYPE*)(void*)>(array8, 2)(array8);
  }
  inflate_checks();
  edge_checks(factory);
  {  // (2026-12-25) page destinations: the title fills their lists of pages before Submit, not before it enqueues them. A queue that is half full by then must not run them.
    const hle::ShimModule* x = hle::ShimRegistry::instance().find("xmem.dll");
    const auto of = [&](const char* name) { auto e = x ? x->exports.find(name) : decltype(x->exports)::const_iterator{}; return x && e != x->exports.end() ? e->second : nullptr; };
    using Allocate = BOOL(WINAPI*)(ULONG64, SIZE_T*, ULONG_PTR*);
    const auto allocate = reinterpret_cast<Allocate>(of("XMemAllocatePhysicalPages"));
    constexpr uint32_t kReads = 24;  // the queue holds 32: half full after 16
    ULONG_PTR pages[kReads + 1] = {};
    SIZE_T count = kReads + 1;
    expect(allocate && allocate(0, &count, pages) && count == kReads + 1, "25 physical pages");
    void *status = nullptr, *queue32 = nullptr;
    slot<HRESULT(STDMETHODCALLTYPE*)(void*, UINT32, const char*, const GUID*, void**)>(factory, 5)(factory, 1, "test pages", nullptr, &status);
    QueueDesc half{0, 32, 0, "test queue 32", 1};
    slot<HRESULT(STDMETHODCALLTYPE*)(void*, const QueueDesc*, const GUID*, void**)>(factory, 10)(factory, &half, nullptr, &queue32);
    if (!status || !queue32 || count != kReads + 1) return 1;
    uint64_t lists[kReads];
    const uint64_t zero[8] = {};
    for (const ULONG_PTR p : pages) { const uint64_t one = p; hle::xmem::write_pages(&one, 0, zero, sizeof zero); }
    for (uint32_t k = 0; k < kReads; ++k) {
      lists[k] = pages[kReads];  // what an earlier use of the list left there: a page of somebody else
      Request r{1ull << 21, &lists[k], 0, n, file, 16 + sizeof kZlib, n, 0, 0, "pages"};
      enqueue(queue32, &r);
    }
    enqueue_status(queue32, status, 0);
    Sleep(50);  // time for a self-submission to do its harm
    for (uint32_t k = 0; k < kReads; ++k) lists[k] = pages[k];
    submit(queue32);
    std::memset(lists, 0xFF, sizeof lists);  // and once Submit is back the lists are the title's again
    for (int k = 0; k < 5000 && !complete(status, 0); ++k) Sleep(1);
    uint32_t right = 0;
    char got[37] = {};
    for (uint32_t k = 0; k < kReads; ++k) right += hle::xmem::read_physical(pages[k] * 4096, got, n) && std::memcmp(got, kPlain, n) == 0;
    expect(complete(status, 0) && result(status, 0) == S_OK && right == kReads, std::format("{} of {} reads arrived in the pages the lists named at Submit", right, kReads));
    expect(hle::xmem::read_physical(pages[kReads] * 4096, got, n) && std::memcmp(got, zero, n) == 0, "the page the lists named before was left alone");
    slot<void(STDMETHODCALLTYPE*)(void*)>(queue32, 8)(queue32);
    slot<ULONG(STDMETHODCALLTYPE*)(void*)>(queue32, 2)(queue32);
    slot<ULONG(STDMETHODCALLTYPE*)(void*)>(status, 2)(status);
  }
  slot<void(STDMETHODCALLTYPE*)(void*)>(queue, 8)(queue);
  slot<ULONG(STDMETHODCALLTYPE*)(void*)>(queue, 2)(queue);
  slot<ULONG(STDMETHODCALLTYPE*)(void*)>(array, 2)(array);
  slot<ULONG(STDMETHODCALLTYPE*)(void*)>(file, 2)(file);
  std::error_code ec;
  std::filesystem::remove(path, ec);
  std::printf("selftest-dstorage: %d failure(s)\n", g_fail);
  return g_fail ? 1 : 0;
}

#include "app/dstorage_bench.inl"

}  // namespace gdk::app
