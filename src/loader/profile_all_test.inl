// profile_all_test.inl (2026-12-27): the profiler on threads whose doings are known. Included by loader.cpp behind profile_all.inl; called by `gdkcompat selftest-park`.
// "The title's code" is a page of our own with three small functions, so its frames are the title's to the profiler.
namespace profile_all_test {

struct Title {  // the page
  uint8_t* at = nullptr;
  RUNTIME_FUNCTION fn[1]{};
  using Call = void (*)(void (*)(void*), void*);
  using Until = void (*)(uint64_t);
  Title() {
    at = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!at) return;
    // sub rsp,28h; mov rax,rcx; mov rcx,rdx; call rax; add rsp,28h; ret
    const uint8_t call[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xC8, 0x48, 0x89, 0xD1, 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3};
    // again: rdtsc; shl rdx,32; or rax,rdx; cmp rax,rcx; jb again; ret
    const uint8_t until[] = {0x0F, 0x31, 0x48, 0xC1, 0xE2, 0x20, 0x48, 0x09, 0xD0, 0x48, 0x39, 0xC8, 0x72, 0xF2, 0xC3};
    const uint8_t unwind[] = {0x01, 0x04, 0x01, 0x00, 0x04, 0x42, 0x00, 0x00};  // version 1, prologue of 4 bytes, one code: 28h bytes
    std::memcpy(at, call, sizeof call), std::memcpy(at + 256, until, sizeof until), std::memcpy(at + 512, unwind, sizeof unwind);
    fn[0].BeginAddress = 0, fn[0].EndAddress = sizeof call, fn[0].UnwindData = 512;
    RtlAddFunctionTable(fn, 1, reinterpret_cast<DWORD64>(at));
  }
  ~Title() {
    if (at) RtlDeleteFunctionTable(fn), VirtualFree(at, 0, MEM_RELEASE);
  }
  void call(void (*f)(void*), void* arg) const { reinterpret_cast<Call>(at)(f, arg); }
  void spin(uint64_t cycles) const { reinterpret_cast<Until>(at + 256)(__rdtsc() + cycles); }
};
struct Shared {
  std::atomic<bool> stop{false};
  HANDLE never = nullptr;
  std::mutex held;
  std::atomic<uint64_t> seed{1};
  double waited = 0;  // ms
};
__declspec(noinline) void works_in_ours(void* p) {
  auto& s = *static_cast<Shared*>(p);
  uint64_t v = s.seed;
  while (!s.stop.load(std::memory_order_relaxed))
    for (int k = 0; k < 1000; ++k) v = v * 0x9E3779B97F4A7C15ull + 7;
  s.seed = v;
}
__declspec(noinline) void waits_in_ours(void* p) {
  auto& s = *static_cast<Shared*>(p);
  WaitForSingleObject(s.never, INFINITE);
  s.seed += 3;
}
__declspec(noinline) void presents_in_ours(void* p) {
  auto& s = *static_cast<Shared*>(p);
  profile_all::mark(true);
  const int64_t t0 = profile_all::ticks();
  WaitForSingleObject(s.never, 15);
  s.waited += double(profile_all::ticks() - t0) / profile_all::ticks_per_ms();
  profile_all::mark(false);
}
__declspec(noinline) void locks_and_allocates(void* p) {  // holds the heap's lock or this one nearly always: whoever takes either while it is suspended stands still
  auto& s = *static_cast<Shared*>(p);
  std::vector<void*> v;
  while (!s.stop.load(std::memory_order_relaxed)) {
    for (size_t k = 0; k < 64; ++k) v.push_back(std::malloc(64 + k * 700));
    std::lock_guard g(s.held);
    for (void* q : v) std::free(q);
    v.clear();
  }
}
__declspec(noinline) uint64_t deep(Shared& s, int n) {  // 40 frames of over 1 KB: past the copy of the stack
  volatile uint8_t room[1024];
  room[n & 1023] = uint8_t(n);
  if (n) return deep(s, n - 1) + room[n & 1023];
  works_in_ours(&s);
  return room[0];
}
__declspec(noinline) void works_deep_down(void* p) { static_cast<Shared*>(p)->seed += deep(*static_cast<Shared*>(p), 40); }

// "" when all is as it should be. `tell`: the report on the console.
std::string once(bool tell) {
  const Title title;
  if (!title.at) return "no page for the title's code";
  Shared s;
  s.never = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  double pictures = 0, title_ms = 0;
  std::vector<std::thread> t;
  std::vector<DWORD> id;
  const auto start = [&](auto f) {
    std::atomic<DWORD> mine{0};
    t.emplace_back([&mine, f] { mine = GetCurrentThreadId(), f(); });
    while (!mine) std::this_thread::yield();
    id.push_back(mine);
  };
  start([&] { title.call(&works_in_ours, &s); });
  start([&] { title.call(&waits_in_ours, &s); });
  start([&] { while (!s.stop) title.spin(1'000'000); });
  start([&] {
    while (!s.stop) {
      title.call(&presents_in_ours, &s), ++pictures;
      const int64_t t0 = profile_all::ticks();
      title.spin(20'000'000);
      title_ms += double(profile_all::ticks() - t0) / profile_all::ticks_per_ms();
    }
  });
  start([&] { locks_and_allocates(&s); });
  start([&] { title.call(&locks_and_allocates, &s); });
  start([&] { title.call(&works_deep_down, &s); });
  const profile_all::Report r = profile_all::run(2.0, 3000, {{reinterpret_cast<uint64_t>(title.at), reinterpret_cast<uint64_t>(title.at) + 4096}});
  s.stop = true, SetEvent(s.never);
  for (std::thread& x : t) x.join();
  CloseHandle(s.never);
  if (tell)
    for (const std::string& x : r.text) std::printf("%s\n", x.c_str());
  std::string wrong;
  const auto check = [&](bool ok, std::string what) { if (!ok) wrong += (wrong.empty() ? "" : "; ") + what; };
  const auto row = [&](size_t k) -> const profile_all::Row& {
    static const profile_all::Row none{};
    for (const auto& x : r.rows)
      if (x.id == id[k]) return x;
    return none;
  };
  const double whole = r.seconds * 1000;
  check(r.looks > 100 && whole > 1500, std::format("{} looks in {:.0f} ms", r.looks, whole));
  check(r.own > 0 && r.own < 0.05, std::format("it cost {:.1f} % of a core", r.own * 100));
  const auto& a = row(0);
  check(a.titles && a.use > 0.05 && a.ours > 0.9 * a.run && a.through > 0.9 * a.run && a.run > 0.8 * whole, std::format("a thread in our code: {:.0f} % of a core, ran {:.0f} ms, ours {:.0f}, through ours {:.0f}", a.use * 100, a.run, a.ours, a.through));
  const auto& b = row(1);
  check(b.titles && b.run < 0.02 * whole && b.wait > 0.95 * whole, std::format("a thread that waits: ran {:.0f} ms, waited {:.0f} of {:.0f}", b.run, b.wait, whole));
  const auto& c = row(2);
  check(c.titles && c.title > 0.9 * c.run && c.run > 0.8 * whole, std::format("a thread in the title's code: ran {:.0f} ms, title {:.0f}", c.run, c.title));
  const auto& g = row(6);
  check(g.titles && g.through > 0.9 * g.run && g.run > 0.8 * whole, std::format("a thread deep down in our code: ran {:.0f} ms, through ours {:.0f}", g.run, g.through));
  check(row(4).run + row(4).wait > 0.8 * whole && !row(4).titles && row(5).titles, "the two threads that lock and allocate");
  double waits = 0, runs = 0;
  for (const auto& [what, ms] : r.presenter) (what.starts_with("the title's own code") ? runs : waits) += ms.first + ms.second;
  const double is_wait = s.waited / pictures, is_run = title_ms / pictures;
  check(r.presents == id[3] && r.pictures > 6 && std::abs(r.picture_ms - is_wait - is_run) < 0.35 * r.picture_ms + 3, std::format("pictures of {:.1f} ms, by its own clock {:.1f}", r.picture_ms, is_wait + is_run));
  check(std::abs(waits - is_wait) < 0.35 * is_wait + 3 && std::abs(runs - is_run) < 0.35 * is_run + 3 && std::abs(r.held_ms - is_wait) < 0.35 * is_wait + 3,
        std::format("the presenting thread: waits {:.1f} ms (really {:.1f}; inside PresentX {:.1f}), runs {:.1f} ms (really {:.1f})", waits, is_wait, r.held_ms, runs, is_run));
  return wrong;
}

std::string run(bool tell) {  // (beside other work of the machine: one good try of three is enough)
  std::string wrong;
  for (int k = 0; k < 3; ++k)
    if (wrong = once(tell); wrong.empty()) break;
  return wrong;
}

}  // namespace profile_all_test
