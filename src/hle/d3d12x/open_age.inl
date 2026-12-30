// open_age.inl (2026-12-26, speed and memory), part of lean_bind.cpp: textures the title has taken away leave the lists of the programs that find theirs at run time.
// Such a list only grew until its places were all taken (LeanOpen::open; up to 640 in the form with the larger arrays), for nothing tells which of its textures a program still reads: exec360 had
// 84 programs with 21,512 entries. Each entry is looked up and hashed at every dispatch (images were 43 of its 75 us), keeps its image alive, and is sent again whenever the title puts something
// else where the texture was. But a program finds a T# in the title's own table of descriptors, and the title empties the places of what it lets go: of the 36,566 different T#s in exec357's
// table 26 % were gone after 24 s and 35 % after 77 (T/agent24/fit/heap.py). So a thread looks through the tables every two seconds, and an entry that stood there at an earlier look and is missing at
// two in a row leaves the list. One that was never seen there (it comes from somewhere else) stays; so does, for good, one that is asked for again after it left.
// GDK_OPEN_AGE=0: off; GDK_OPEN_AGE_MS: from look to look.
uint64_t title_look_key(const uint32_t* t) {  // which texture it is, not how it is read: the address, format and size; of word 3 the type and the layout
  uint64_t h = (uint64_t(t[0]) | uint64_t(t[1]) << 32) * 0x9E3779B97F4A7C15ull;
  h = (h ^ h >> 31 ^ (uint64_t(t[2]) | uint64_t(t[3] & 0xF1F00000u) << 32)) * 0xFF51AFD7ED558CCDull;
  h ^= h >> 29;
  return h ? h : 1;
}
bool TitleLook::has(uint64_t key) const {
  if (slots.empty()) return false;
  for (size_t mask = slots.size() - 1, at = size_t(key) & mask;; at = (at + 1) & mask) {
    if (slots[at] == key) return true;
    if (!slots[at]) return false;
  }
}
std::shared_ptr<const TitleLook> title_look(std::span<const std::pair<uint64_t, uint64_t>> tables, uint64_t number, uint64_t begun, bool (*read)(void*, uint64_t, size_t)) {
  auto l = std::make_shared<TitleLook>();
  l->number = number, l->begun = begun;
  std::vector<uint64_t> keys;
  std::vector<uint32_t> part(65536 / 4);
  for (const auto& [start, bytes] : tables)
    for (uint64_t at = 0; at < bytes; at += 65536) {
      const size_t n = size_t(std::min<uint64_t>(65536, bytes - at)) & ~size_t(31);
      if (!n || !read(part.data(), start + at, n)) { l->whole = l->whole && !n; continue; }
      for (size_t k = 0; k < n / 4; k += 8)
        if ((part[k + 3] >> 28) >= 8 && (part[k] | (part[k + 1] & 0xFF))) keys.push_back(title_look_key(&part[k]));
    }
  l->rows = keys.size();
  if (keys.empty()) return l;
  l->slots.assign(std::bit_ceil(keys.size() * 2), 0);
  for (const uint64_t key : keys)
    for (size_t mask = l->slots.size() - 1, at = size_t(key) & mask;; at = (at + 1) & mask) {
      if (l->slots[at] == key) break;
      if (!l->slots[at]) { l->slots[at] = key, ++l->different; break; }
    }
  return l;
}
namespace {
std::mutex g_look_lock;
std::shared_ptr<const TitleLook> g_look;                        // (g_look_lock) the last whole one
std::atomic<uint64_t> g_look_number{0};                         // ... its number
std::atomic<uint64_t> g_look_us{0}, g_aged_out{0}, g_aged_back{0};
std::atomic<int64_t> g_in_lists{0}, g_lists{0};
bool read_table(void* to, uint64_t from, size_t n) {
  __try { std::memcpy(to, reinterpret_cast<const void*>(from), n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }  // (a table the title has just destroyed)
}
void begin_title_looks() {
  static std::atomic<bool> begun{false};
  if (begun.exchange(true)) return;
  std::thread([] {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    static const DWORD every = [] { const char* v = std::getenv("GDK_OPEN_AGE_MS"); return v && *v ? std::max<DWORD>(100, DWORD(std::strtoul(v, nullptr, 10))) : 2000u; }();
    uint64_t told = GetTickCount64(), out = 0, back = 0;
    for (uint64_t number = 1;; ++number) {
      Sleep(every);
      const auto t0 = std::chrono::steady_clock::now();
      const auto tables = title_image_tables();
      auto l = title_look(tables, number, GetTickCount64(), read_table);
      const uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
      g_look_us = us;
      const size_t rows = l->rows, different = l->different;
      if (l->whole && rows) {
        HeldFirst first;  // (common/held_first.h)
        std::lock_guard g(g_look_lock);
        g_look = std::move(l), g_look_number.store(number, std::memory_order_release);
      }
      if (const uint64_t now = GetTickCount64(); now - told >= 10000 && (g_aged_out != out || g_aged_back != back)) {
        told = now, out = g_aged_out, back = g_aged_back;
        log::info("d3d12x: textures found at run time: {} left the programs' lists because the title had taken them out of its tables, {} of them came back; {} programs hold {}; the tables: {} T#s, {} different, a look takes {:.1f} ms",
                  out, back, g_lists.load(), g_in_lists.load(), rows, different, double(us) / 1000);
      }
    }
  }).detach();
}
}  // namespace
bool open_age_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_OPEN_AGE"); return !(v && *v == '0'); }() && lean_open_lists();
  return on;
}
bool lean_open_age(LeanOpen& s, const TitleLook& l, uint64_t now) {
  constexpr uint8_t kStays = 255;
  constexpr uint64_t kSoon = 120000;  // ms
  s.aged_at = l.number;
  s.open_at.resize(s.open.size(), 0), s.open_place.resize(s.open.size());  // (heap_slots.inl: where each stands in the title's heap)
  std::erase_if(s.aged_out, [&](const auto& o) { return o.second + kSoon < now; });
  size_t to = 0;
  for (size_t k = 0; k < s.open.size(); ++k) {
    const uint64_t key = title_look_key(s.open[k].data());
    uint8_t& how = s.aged[key];  // 0: never seen in a table; 1: there at the last look, 2: not there at that one
    if (!how && !s.aged_out.empty() && std::any_of(s.aged_out.begin(), s.aged_out.end(), [&](const auto& o) { return o.first == key; })) how = kStays, ++g_aged_back;
    if (how != kStays) {
      if (l.has(key)) how = 1;
      else if (how && s.open_at[k] + 1000 < l.begun && ++how > 2) {
        s.aged.erase(key), ++g_aged_out;
        if (s.aged_out.size() < 1024) s.aged_out.push_back({key, now});
        continue;
      }
    }
    if (to != k) s.open[to] = s.open[k], s.open_at[to] = s.open_at[k], s.open_place[to] = s.open_place[k];
    ++to;
  }
  const bool some = to != s.open.size();
  if (some) s.open.resize(to), s.open_at.resize(to), s.open_place.resize(to), ++s.changes;
  if (s.aged.size() > 4 * s.open.size() + 64) {  // of what left in another way
    std::unordered_map<uint64_t, uint8_t> kept;
    for (const auto& t : s.open) if (const auto it = s.aged.find(title_look_key(t.data())); it != s.aged.end()) kept.insert(*it);
    s.aged = std::move(kept);
  }
  if (!s.aged_count && to) ++g_lists;
  if (s.aged_count && !to) --g_lists;
  g_in_lists += int64_t(to) - int64_t(s.aged_count), s.aged_count = to;
  return some;
}
bool lean_open_age(LeanOpen& s) {
  if (!open_age_on()) return false;
  begin_title_looks();
  const uint64_t number = g_look_number.load(std::memory_order_acquire);
  if (number == s.aged_at || s.open.empty()) return false;
  std::shared_ptr<const TitleLook> l;
  {
    std::lock_guard g(g_look_lock);
    l = g_look;
  }
  return l && lean_open_age(s, *l, GetTickCount64());
}
