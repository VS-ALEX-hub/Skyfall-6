// (2026-12-24) GDK_FRAME_COSTS=1 (and with GDK_PLAYTEST): every 10 s, where the replay thread's time goes: by recorded command, and for draws by what they draw into. Included by d3d12x.cpp.
bool frame_costs_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_FRAME_COSTS"); return (v && *v == '1') || replay::playtest(); }();
  return on;
}
// (2026-12-24, speed) The processor and the graphics chip share one power budget: what a thread burns, the chip lacks. Every 10 s: how many of the processor's
// threads this process keeps busy, which of its threads they are (their descriptions, else where they began), and the clock (a loop of known length).
void tell_threads(double seconds) {
  static std::map<DWORD, uint64_t> before;
  const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return;
  std::map<DWORD, uint64_t> now;
  std::vector<std::pair<uint64_t, std::string>> rows;
  uint64_t all = 0;
  THREADENTRY32 e{sizeof e};
  for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
    if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
    const HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, e.th32ThreadID);
    if (!h) continue;
    FILETIME c{}, x{}, k{}, u{};
    if (GetThreadTimes(h, &c, &x, &k, &u)) {
      const uint64_t kt = uint64_t(k.dwHighDateTime) << 32 | k.dwLowDateTime, t = kt + (uint64_t(u.dwHighDateTime) << 32 | u.dwLowDateTime);  // 100 ns
      now[e.th32ThreadID] = t;
      const auto was = before.find(e.th32ThreadID);
      const uint64_t d = was == before.end() ? 0 : t - was->second;
      all += d;
      if (double(d) * 1e-7 > 0.02 * seconds) {
        PWSTR name = nullptr;
        std::string who;
        if (SUCCEEDED(GetThreadDescription(h, &name)) && name) for (const wchar_t* w = name; *w; ++w) who += *w < 128 ? char(*w) : '?';
        LocalFree(name);
        rows.push_back({d, std::format(" {}{:.0f}%", who.empty() ? std::format("thread {} ", e.th32ThreadID) : who + " ", double(d) * 1e-5 / seconds)});
      }
    }
    CloseHandle(h);
  }
  CloseHandle(snap);
  const bool first = before.empty();
  before.swap(now);
  if (first) return;
  LARGE_INTEGER f, a, b;
  QueryPerformanceFrequency(&f), QueryPerformanceCounter(&a);
  volatile uint64_t seed = 3;
  uint64_t v = seed;
  for (int i = 0; i < 100000; ++i) v = v * 0x9E3779B97F4A7C15ull + 1;  // four cycles each: every step waits for the one before
  seed = v;
  QueryPerformanceCounter(&b);
  std::sort(rows.rbegin(), rows.rend());
  std::string t;
  for (size_t k = 0; k < rows.size() && k < 24; ++k) t += rows[k].second + (k + 1 < rows.size() && k < 23 ? "," : "");
  log::info("d3d12x: the processor, last {:.0f} s: {:.1f} of {} threads busy with this process, about {:.1f} GHz here; by thread:{}", seconds, double(all) * 1e-7 / seconds,
            GetActiveProcessorCount(ALL_PROCESSOR_GROUPS), 400000.0 * double(f.QuadPart) / double(std::max<int64_t>(1, b.QuadPart - a.QuadPart)) * 1e-9, t);
}
struct FrameCosts {  // (the one replay thread)
  struct Sum { uint64_t ticks = 0, n = 0, mesh = 0; };
  std::array<Sum, 256> slots{};
  struct Pass { uint64_t colour = 0, depth = 0; uint32_t targets = 0; auto operator<=>(const Pass&) const = default; };
  struct Into : Sum { uint32_t w = 0, h = 0; };
  std::map<Pass, Into> passes;
  uint64_t present = 0, tick0 = 0;
  std::chrono::steady_clock::time_point at{};
  void tell() {
    const auto now = std::chrono::steady_clock::now();
    if (at == std::chrono::steady_clock::time_point{}) { at = now, tick0 = __rdtsc(), present = vkhost::present::presented(); return; }
    const double s = std::chrono::duration<double>(now - at).count();
    if (s < 10) return;
    tell_threads(s);
    const double per_ms = double(__rdtsc() - tick0) / (s * 1000), frames = double(std::max<uint64_t>(vkhost::present::presented() - present, 1));
    std::vector<std::pair<uint64_t, std::string>> rows;
    for (size_t k = 0; k < slots.size(); ++k)
      if (slots[k].ticks) rows.push_back({slots[k].ticks, std::format(" slot {}: {:.1f} ms / {:.0f};", k, double(slots[k].ticks) / per_ms / frames, double(slots[k].n) / frames)});
    const auto out = [&](const char* what, size_t most) {
      std::sort(rows.rbegin(), rows.rend());
      std::string t;
      for (size_t k = 0; k < rows.size() && k < most; ++k) t += rows[k].second;
      log::info("d3d12x: frame costs, a frame ({:.0f} in 10 s), {}:{}", frames, what, t);
    };
    out("by command", 14), rows.clear();
    for (const auto& [p, i] : passes)
      rows.push_back({i.ticks, std::format("\n    0x{:x} x{} depth 0x{:x} {}x{}: {:.1f} ms, {:.0f} draws ({:.0f} mesh)", p.colour, p.targets, p.depth, i.w, i.h, double(i.ticks) / per_ms / frames,
                                           double(i.n) / frames, double(i.mesh) / frames)});
    out("draws by target", 30);
    slots = {}, passes.clear(), at = now, tick0 = __rdtsc(), present = vkhost::present::presented();
  }
} g_frame_costs;
struct CommandCost {
  const uint32_t slot;
  const uint64_t t0 = frame_costs_on() ? __rdtsc() : 0;
  ~CommandCost() { if (t0) { auto& s = g_frame_costs.slots[slot & 255]; s.ticks += __rdtsc() - t0, ++s.n; } }
};
struct DrawCost {
  uint64_t rtv, dsv;
  uint32_t targets;
  bool mesh;
  const uint64_t t0 = frame_costs_on() ? __rdtsc() : 0;
  ~DrawCost() {
    if (!t0) return;
    const uint64_t took = __rdtsc() - t0;
    TargetRecord c{}, d{};
    D3D12_RESOURCE_DESC cd{}, dd{};
    const bool has = targets && rtv && read_rtv(rtv, c, cd), deep = dsv && read_dsv(dsv, d, dd);
    auto& i = g_frame_costs.passes[{has ? c.address : 0, deep ? d.address : 0, targets}];
    i.ticks += took, ++i.n, i.mesh += mesh, i.w = uint32_t(has ? cd.Width : dd.Width), i.h = has ? cd.Height : dd.Height;
  }
};
