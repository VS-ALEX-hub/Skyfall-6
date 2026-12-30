// The other half of surface_park.inl: which surfaces go, once a present (evict_textures_locked). Behind both tables' definitions.
bool may_park(const vkhost::compute::Image& im) {
  return im.image && !im.alias && im.levels == 1 && im.level == 0 && im.block == 1 && !im.mapped && !vkhost::shadow_allowance_extent(im.width, im.height) && !vkhost::table_allowance_extent(im.width, im.height);
}
bool may_park(const ComposeTarget& c) { return may_park(c.image) && !c.image.depth_aspect; }
bool may_park(const DepthTarget& d) { return may_park(d.image) && !d.store[0].image && !d.store[1].image; }
bool has_contents(const ComposeTarget& c) { return c.cleared; }  // (else its next use clears it)
bool has_contents(const DepthTarget& d) { return !(d.clear_pending && (d.stencil_clear_pending || vkhost::compute::half_depth(d.image))); }
template <class Target>
void go_away(Target& c, bool contents, bool zero, uint64_t at, uint64_t bytes) {
  Parked& p = c.park;
  note_parked(p, c.image);
  p.contents = contents, p.zero = zero, p.at = at, p.bytes = bytes, p.away = true, p.since = GetTickCount64(), ++p.parks;
  ++g_park.parked, g_park.parked_bytes += c.image.held, ++g_park.away, g_park.away_bytes += bytes;
  forget_views(c);
  g_gone_by_chip.add(std::exchange(c.image, vkhost::compute::Image{}));  // (2026-12-30, gone_by_chip.inl: and when the chip is through; before: no batch names it: it was idle for 40 presents, and at most a few are on their way)
}
struct ParkWork {
  std::unique_ptr<vkhost::compute::Readback> read;
  uint64_t key = 0, used = 0;
  bool depth = false;
  uint64_t at = 0;  // its place in the file
  // (2026-12-24, speed) Looking through the bytes and writing them is a worker's: the GPU's memory reads slowly, and exec310's replay thread spent 4 % of its time
  // here, up to 37 % of what the GPU waited for. (Last member: it is waited for before `read` goes.)
  struct Done { bool ok = false, zero = false; };
  std::future<Done> job;
};
std::vector<ParkWork> g_park_work;
template <class Target>
void finish_park(Target* c, ParkWork& w) {
  const auto done = w.job.valid() ? w.job.get() : ParkWork::Done{};
  const uint64_t bytes = w.read->bytes().size();
  const bool goes = c && c->image.image && c->park.used == w.used && done.ok;  // else wanted meanwhile: it stays
  if (w.at != ~0ull && (!goes || done.zero)) g_park_file.free.emplace(bytes, w.at);
  if (goes) go_away(*c, true, done.zero, done.zero ? 0 : w.at, bytes);
}
bool parking_on() { static const bool on = [] { const char* v = GDK_ENV("GDK_PARK"); return !(v && *v == '0'); }(); return on; }
void park_surfaces_locked(bool all = false) {  // all: the self-test's, at once
  if (!parking_on()) return;
  const uint64_t now = vkhost::present::presented(), ms = GetTickCount64();
  for (size_t k = 0; k < g_park_work.size();) {
    ParkWork& w = g_park_work[k];
    if (!w.job.valid()) {
      if (!w.read->done(all)) { ++k; continue; }
      if (w.at = ~0ull; w.read->ok() && g_park_file.place(w.read->bytes().size(), w.at))
        w.job = std::async(std::launch::async, [read = w.read.get(), at = w.at] {
          std::vector<uint8_t> px(read->bytes().begin(), read->bytes().end());
          const bool zero = std::all_of(px.begin(), px.end(), [](uint8_t b) { return !b; });
          return ParkWork::Done{zero || g_park_file.io(true, at, px.data(), px.size()), zero};
        });
    }
    if (!all && w.job.valid() && w.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++k; continue; }
    if (w.depth) finish_park(g_depth.peek(w.key), w);
    else finish_park(g_compose.peek(w.key), w);
    g_park_work.erase(g_park_work.begin() + ptrdiff_t(k));
  }
  static uint64_t told = 0;
  if (g_park.parked && ms - told > 30000) {
    told = ms;
    log::info("d3d12x: parked surfaces: {} away now ({} MiB of contents); {} went so far ({} MiB of memory), {} came back ({} within a minute, {:.1f} ms each), {} failed", g_park.away,
              g_park.away_bytes >> 20, g_park.parked, g_park.parked_bytes >> 20, g_park.back, g_park.back_soon, g_park.back_ms / double(std::max<uint64_t>(1, g_park.back)), g_park.failed);
  }
  if (!g_park_work.empty() || world::held() || (!all && now % 4)) return;  // (world_pause.h, 2026-12-28: in a menu 370 to 720 of the world's surfaces went, and came back in its first picture)
  static const uint64_t below = [] { const char* v = GDK_ENV("GDK_PARK_BELOW_MB"); return (v && *v ? std::strtoull(v, nullptr, 10) : 6000ull) << 20; }();
  if (MEMORYSTATUSEX mem{sizeof mem}; !all && (!GlobalMemoryStatusEx(&mem) || mem.ullAvailPhys >= below)) return;
  struct Idle { uint64_t tick, key; bool depth; };
  std::vector<Idle> idle;
  uint64_t presents = 40, seconds = park_seconds();
  const auto look = [&](auto& table, bool depth) {
    for (auto& [key, c] : table) {
      if (!c || c->park.away || !may_park(*c)) continue;
      if (!c->park.tick) c->park.now();
      if (all || (c->park.used + presents < now && c->park.tick + seconds * 1000 * c->park.patience < ms)) idle.push_back({c->park.tick, key, depth});
    }
  };
  // (2026-12-26, memory) With more than GDK_PARK_TIGHT_MB (9200) of private memory: after 8 seconds and 12 presents. The film changes its shots every few seconds, and at two pictures a second
  // 40 presents are 20 of them. 0: always the usual patience.
  static const uint64_t tight = [] { const char* v = GDK_ENV("GDK_PARK_TIGHT_MB"); return (v && *v ? std::strtoull(v, nullptr, 10) : 9200ull) << 20; }();
  PROCESS_MEMORY_COUNTERS_EX pm{};
  if (tight && K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm) && pm.PrivateUsage > tight)
    presents = std::min<uint64_t>(presents, 12), seconds = std::min<uint64_t>(seconds, 8);
  look(g_compose, false), look(g_depth, true);
  std::sort(idle.begin(), idle.end(), [](const Idle& a, const Idle& b) { return a.tick < b.tick; });
  uint64_t bytes = 0;
  const auto start = [&](auto& c, const Idle& i) {
    if (!has_contents(c)) return go_away(c, false, false, 0, 0);
    ParkWork w{std::make_unique<vkhost::compute::Readback>(), i.key, c.park.used, i.depth};
    if (!w.read->start(c.image)) return;
    bytes += w.read->bytes().size(), g_park_work.push_back(std::move(w));
  };
  for (const Idle& i : idle) {
    if (!all && (bytes >= (12u << 20) || g_park_work.size() >= 24)) break;  // a little at a time
    if (i.depth) start(*g_depth.peek(i.key), i);
    else start(*g_compose.peek(i.key), i);
  }
}
