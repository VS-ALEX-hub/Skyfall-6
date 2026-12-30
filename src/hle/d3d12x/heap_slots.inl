// heap_slots.inl (2026-12-26), part of lean_bind.cpp: the textures a program finds at run time, followed in the title's descriptor heap.
// A program with open sites reads its T#s out of the heap by number and has only those that stand in its list (LeanOpen::open); one that does not reads as nothing and is asked for, and is there a picture
// or two later. The title streams: it writes other levels, or another address, into the texture's own slot. The heaps recorded in exec355 and exec357 (10 and 23 of them, 1 to 11 s apart) changed so in 3,400
// to 5,800 slots within some seconds, nearly always to a T# of the same size and format, and half as many were cleared. Our lists knew nothing of it: each such texture was missing in every program that
// uses it until it had been asked for again, and the T# from before stayed in the list, 640 long for most, where it was looked at in every picture, uploaded again when something else came to its memory, and
// had every set of images fall that it was in.
// Now the list knows the slot of each: what the title writes there takes the old one's place before the next dispatch or draw is recorded. A T# that no slot holds any more leaves the list after two seconds.
// Which slot it is tells an index of the whole heap (HeapSlots), made anew twice a second on a thread of its own. Only textures of the title's are followed: packed texels, or word 5 set, which our own views
// leave zero; a surface's T# may stand in another slot in every picture. One that is asked for again right after it left, twice, is the program's own work, or comes from elsewhere: it stays for good.
// GDK_FOLLOW_SLOTS=0: off.
static bool slot_read(void* to, uint64_t from, size_t bytes) {  // (the heap is the title's to free)
  __try {
    std::memcpy(to, reinterpret_cast<const void*>(from), bytes);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
static bool slot_streams(const uint32_t* t) {
  const uint32_t format = (t[1] >> 20) & 0x1FF;
  return (t[3] >> 28) >= 8 && t[0] && !(t[6] | t[7]) && (t[5] || (format >= 169 && format <= 182));
}
// All but the address, the levels and the least level: the same texture, streamed.
static bool slot_same_texture(const uint32_t* a, const uint32_t* b) {
  return !((a[1] ^ b[1]) & 0xFFF00000u) && a[2] == b[2] && !((a[3] ^ b[3]) & ~0x000FF000u) && a[4] == b[4];
}
static std::pair<uint32_t, uint32_t> slot_hashes(const uint32_t* t) {  // of all of it, and of all but its levels
  const uint64_t a = (uint64_t(t[0]) | uint64_t(t[1]) << 32) * 0x9E3779B97F4A7C15ull, b = (uint64_t(t[2]) | uint64_t(t[4]) << 32) * 0xC2B2AE3D27D4EB4Full;
  uint64_t alike = (a ^ (a >> 29)) + b + (t[3] & ~0x000FF000u) * 0x165667B19E3779F9ull;
  alike = (alike ^ (alike >> 32)) * 0xFF51AFD7ED558CCDull;
  uint64_t all = (alike ^ (uint64_t(t[3]) << 32 | t[5])) * 0xC4CEB9FE1A85EC53ull;
  return {uint32_t(all >> 32), uint32_t(alike >> 32)};
}
uint32_t HeapSlots::find(const uint32_t* t, bool& exact) const {
  exact = false;
  if (of.empty()) return 0;
  const auto [all, alike] = slot_hashes(t);
  uint32_t n = 0, one = 0;
  for (uint32_t h = alike & mask; of[h].slot; h = (h + 1) & mask) {
    if (of[h].alike != alike) continue;
    if (of[h].all == all) return exact = true, of[h].slot;
    ++n, one = of[h].slot;
  }
  return n == 1 ? one : 0;
}
std::shared_ptr<const HeapSlots> heap_slots(uint64_t heap, uint64_t bytes, uint32_t number) {
  auto r = std::make_shared<HeapSlots>();
  r->heap = heap, r->bytes = bytes, r->number = number;
  std::vector<HeapSlots::Entry> found;
  constexpr size_t kPiece = 65536;
  std::vector<uint32_t> piece(kPiece / 4);
  for (uint64_t at = 0; at + 32 <= bytes; at += kPiece) {
    const size_t n = size_t(std::min<uint64_t>(kPiece, bytes - at));
    if (!slot_read(piece.data(), heap + at, n)) continue;
    for (size_t k = 0; k + 8 <= n / 4; k += 8)
      if (slot_streams(&piece[k])) {
        const auto [all, alike] = slot_hashes(&piece[k]);
        found.push_back({uint32_t((at + k * 4) / 32) + 1, all, alike});
      }
  }
  size_t places = 1024;
  while (places < found.size() * 2 + 2) places *= 2;
  r->of.resize(places), r->mask = uint32_t(places - 1);
  for (const HeapSlots::Entry& e : found) {  // in the order of the slots: of equal ones the first counts
    uint32_t h = e.alike & r->mask;
    while (r->of[h].slot && !(r->of[h].alike == e.alike && r->of[h].all == e.all)) h = (h + 1) & r->mask;
    if (!r->of[h].slot) r->of[h] = e, ++r->held;
  }
  return r;
}
LeanFollowed lean_follow(LeanOpen& s, const HeapSlots& in, uint64_t now) {
  LeanFollowed r;
  s.open_at.resize(s.open.size(), 0), s.open_place.resize(s.open.size());
  if (s.let_go.size() > 1024) std::erase_if(s.let_go, [&](const auto& x) { return now - x.second.first > kLeanAway; });
  const auto let_go = [&](uint32_t key) { auto& g = s.let_go[key]; g.first = now, ++g.second; };
  const uint32_t slots = uint32_t(in.bytes / 32);
  size_t kept = 0;
  for (size_t k = 0; k < s.open.size(); ++k) {
    if (k + 8 < s.open.size() && s.open_place[k + 8].slot) _mm_prefetch(reinterpret_cast<const char*>(in.heap + uint64_t(s.open_place[k + 8].slot - 1) * 32), _MM_HINT_T0);
    std::array<uint32_t, 8> t = s.open[k], h{};
    LeanOpen::Place p = s.open_place[k];
    bool stays = true;
    if (slot_streams(t.data())) {
      // What stands in a slot now. Should the title be writing it: half of a T# is asked for by nobody, and the next look puts it right.
      const auto there = [&](uint32_t slot) { return slot && slot <= slots && slot_read(h.data(), in.heap + uint64_t(slot - 1) * 32, 32) && slot_streams(h.data()) && slot_same_texture(h.data(), t.data()); };
      const auto becomes = [&](uint32_t slot) {
        const uint32_t key = lg::lean_open_key(t.data());
        if (s.own.contains(key)) return;
        let_go(key), ++r.other;
        for (size_t j = 0; j < s.open.size() && stays; ++j)
          if (j != k && (j < kept || j > k) && s.open[j] == h) s.open_place[j] = {slot, in.number, 0}, stays = false;  // (it has asked for that one already)
        t = h, p = {slot, in.number, 0};
      };
      if (p.slot) {
        if (there(p.slot)) {
          if (h != t) becomes(p.slot);
        } else {
          p = {0, in.number, now};  // (looked for by the next index: this one may be older than the change)
        }
      } else if (p.looked != in.number) {
        p.looked = in.number;
        bool exact = false;
        const uint32_t slot = in.find(t.data(), exact);
        if (exact) p = {slot, in.number, 0};
        else if (there(slot) && h != t && !s.own.contains(lg::lean_open_key(t.data()))) becomes(slot);
        else if (!p.away) p.away = now;
        else if (now - p.away >= kLeanAway && now - s.open_at[k] >= kLeanAway && !s.own.contains(lg::lean_open_key(t.data()))) let_go(lg::lean_open_key(t.data())), stays = false, ++r.left;
      }
    }
    if (!stays) continue;
    s.open[kept] = t, s.open_at[kept] = s.open_at[k], s.open_place[kept] = p, ++kept;
  }
  s.open.resize(kept), s.open_at.resize(kept), s.open_place.resize(kept);
  if (r.other + r.left) ++s.changes;
  return r;
}
// Asked for again: whoever is, right after it left for the second time, is none of the heap's. (Once is no sign: a dispatch from before it was in the list may still ask.)
static void slot_asked_again(LeanOpen& s, uint32_t key, uint64_t now) {
  const auto was = s.let_go.find(key);
  if (was == s.let_go.end() || was->second.second < 2 || now - was->second.first >= kLeanAway) return;
  s.own.insert(key), s.let_go.erase(was);
}
// The newest index of a heap. Whoever asks for it keeps the scans going: one twice a second, until nobody has asked for five seconds.
struct HeapWatch {
  struct Of { uint64_t heap = 0, bytes = 0, asked = 0; std::shared_ptr<const HeapSlots> newest; };
  std::mutex m;
  std::condition_variable more;
  std::vector<Of> heaps;  // (the title has two)
  std::atomic<uint32_t> scans{0};
  double ms = 0;
  bool runs = false;
  std::shared_ptr<const HeapSlots> of(uint64_t heap, uint64_t bytes, uint64_t now) {
    std::lock_guard g(m);
    auto x = std::find_if(heaps.begin(), heaps.end(), [&](const Of& o) { return o.heap == heap && o.bytes == bytes; });
    if (x == heaps.end()) {
      if (heaps.size() >= 4) heaps.erase(std::min_element(heaps.begin(), heaps.end(), [](const Of& a, const Of& b) { return a.asked < b.asked; }));
      heaps.push_back({heap, bytes, 0, nullptr}), x = heaps.end() - 1;
    }
    const bool slept = now - x->asked > 4000;
    x->asked = now;
    if (!runs) {
      const HANDLE t = CreateThread(nullptr, 1u << 20, [](void* self) -> DWORD { for (;;) static_cast<HeapWatch*>(self)->turn(); }, this, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
      if (t) runs = true, SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL), CloseHandle(t);
    } else if (slept) {
      more.notify_one();
    }
    return x->newest;
  }
  void turn() {
    std::vector<Of> now;
    {
      HeldFirst first;  // (common/held_first.h)
      std::unique_lock w(m);
      const auto wanted = [](const Of& o) { return GetTickCount64() - o.asked <= 5000; };
      more.wait(w, [&] { return std::any_of(heaps.begin(), heaps.end(), wanted); });
      std::copy_if(heaps.begin(), heaps.end(), std::back_inserter(now), wanted);
    }
    for (Of& o : now) {
      const auto t0 = std::chrono::steady_clock::now();
      o.newest = heap_slots(o.heap, o.bytes, ++scans);
      const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      HeldFirst first;
      std::lock_guard g(m);
      ms += took;
      for (Of& x : heaps) if (x.heap == o.heap && x.bytes == o.bytes) x.newest = o.newest;
    }
    Sleep(500);
  }
};
void lean_follow(LeanOpen& s, uint64_t heap, uint64_t bytes) {
  static const bool on = [] { const char* v = std::getenv("GDK_FOLLOW_SLOTS"); return !(v && *v == '0'); }();
  static HeapWatch& watch = *new HeapWatch;  // (never destroyed: its thread runs until the process ends)
  if (!on || !lean_open_lists() || !heap || bytes < 32 || s.open.empty()) return;
  const uint64_t now = GetTickCount64();
  if (now - s.followed_at < 24) return;  // (a program runs up to some hundred times a picture, which takes ten times as long)
  s.followed_at = now;
  const auto in = watch.of(heap, bytes, now);
  if (!in) return;
  const LeanFollowed f = lean_follow(s, *in, now);
  static std::mutex m;
  static uint64_t since = 0, looks = 0, entries = 0, other = 0, left = 0, own = 0, away = 0;
  static uint32_t scans = 0;
  std::lock_guard g(m);
  if (!since) since = now;
  ++looks, entries += s.open.size(), other += f.other, left += f.left, own += s.own.size();
  for (const auto& p : s.open_place) away += !p.slot;
  if (now - since < 10000) return;
  double ms = 0;
  uint32_t made = 0;
  {
    std::lock_guard w(watch.m);
    ms = std::exchange(watch.ms, 0.0), made = watch.scans - scans, scans = watch.scans;
  }
  log::info("replay: lean: textures found at run time, last {:.0f} s: {} looks at lists of {:.0f} on average ({:.0f} in no slot, {:.1f} kept as the program's own); {} became others in their slots, {} left, no slot "
            "holding them; {} indexes of the title's {} streamed textures made, {:.1f} ms each", double(now - since) / 1000, looks, double(entries) / double(looks), double(away) / double(looks),
            double(own) / double(looks), other, left, made, in->held, made ? ms / made : 0.0);
  since = now, looks = entries = other = left = own = away = 0;
}
