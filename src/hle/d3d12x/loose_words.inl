// loose_words.inl (2026-12-29, speed), part of draws_ahead_walk.inl: GDK_PLAY_LOOSE_WORDS, a part of the low graphics setting: a draw does not wait for words of the chip's by which its scalar code only chooses
// among textures.
//
// In the quiet scenes of the evening of 29 December (22:15:21) one plain draw a picture stood 30 to 42 ms for 8 bytes that a dispatch of the same picture writes: pso 51940 is that DISPATCH (how bright the
// picture is made, and 1 / it: 16 bytes at two places in turn, new in every picture; the surfaces' programs find them by the V# at 0x2a0 of their table and multiply their colour by them). Which draw reads them there the log did not say.
// Of 348 captured programs of that play every one that reads 8 bytes of a buffer for its descriptors does so in the scalar code that looks for textures.
// The program reads them on the chip, in its turn. We only need them to know which textures to have at hand, and for that the thread waited until the chip had come so far. Now the textures of every way the words may send it are at hand: the scalar code is walked with the words as they stand and with kValues - 1 made-up ones (zeros, ones, large and small numbers, two unlike
// words). What the draw shows is the program's own work with the chip's own words, as before; it has some textures more to choose from.
// A place is found when a draw has waited for it. Then the made-up words are tried where we know the answer: kTrust times the thread waits as before, and the made-up words ALONE must lead to every texture the true ones lead to.
// If they do not once (the words are an address or a number of a texture), that place is waited for as ever. Afterwards it is looked at again whenever other words stand there than at the last look, and at one use in kAgain.
// The line every 10 s also names the waits this does nothing for: words that are not read by scalar code that looks for textures.
// GDK_PLAY_LOOSE_WORDS=0 or 1 by itself; the normal mode waits as before.
namespace loose {
constexpr uint32_t kPlaces = 48, kValues = 10, kAgain = 8;
constexpr int32_t kTrust = 16;
int g_test = -1;  // (selftest-park) 0 off, 1 on
bool on() {
  static const bool v = [] {
    const char *const own = GDK_ENV("GDK_PLAY_LOOSE_WORDS"), *const mode = GDK_ENV("GDK_PLAY_MODE");
    return own && *own ? *own != '0' : mode && *mode && *mode != '0';
  }();
  return g_test < 0 ? v : g_test != 0;
}
struct Place {  // the replaying thread writes, the workers read. right: how often the made-up words were enough; kTrust: nobody waits; below 0: never
  std::atomic<uint64_t> at{0};
  std::atomic<uint32_t> words{0}, pso{~0u};
  std::atomic<int32_t> right{-1};
  uint64_t looked_at = 0;  // (the replaying thread) the first two words at the last look
};
struct State {
  std::array<Place, kPlaces> places;
  std::atomic<uint32_t> n{0};
  std::atomic<uint64_t> programs{0};  // a bit for each program that has a place (its number modulo 64): the others need not look
  uint64_t passed = 0, open = 0, looked = 0, missed = 0, waits = 0, cycles = 0, turn = 0;  // (the replaying thread) since the last line, but for the turn
  uint64_t others = 0, other_cycles = 0, trusted_waits = 0;  // waits for what scalar code does not read; for places that are trusted
  uint32_t other_pso = ~0u;                                 // ... the last of these: which draw, and where
  uint64_t other_at = 0;
};
State& state() { static State& s = *new State; return s; }
Place* find(uint32_t pso, uint64_t at, uint32_t words) {
  State& s = state();
  if (!(s.programs.load(std::memory_order_acquire) >> (pso & 63) & 1)) return nullptr;
  const uint32_t n = s.n.load(std::memory_order_acquire);
  for (uint32_t k = 0; k < n; ++k)
    if (Place& p = s.places[k]; p.pso.load(std::memory_order_relaxed) == pso)
      if (const uint64_t from = p.at.load(std::memory_order_relaxed); at >= from && at + words * 4ull <= from + p.words.load(std::memory_order_relaxed) * 4ull) return &p;
  return nullptr;
}
uint32_t made_up(uint32_t which, uint32_t word) {  // which: 1 to kValues - 1
  constexpr std::array<uint32_t, 7> kSame{0u, 0x3F800000u, 0xBF800000u, 0xFFFFFFFFu, 1u, 0x7149F2CAu, 0xF149F2CAu};  // 0, 1.0, -1.0, all bits, 1, 1e30, -1e30
  return which <= kSame.size() ? kSame[which - 1] : (word & 1) == (which & 1) ? 0u : 0x7149F2CAu;
}
struct Open {  // of one draw: which words stand in the open places in this walk (0: those there are)
  uint32_t which = 0, met = 0, trusted = 0;
  uint64_t at = 0;
};
bool read(Open& o, Log& log, uint32_t pso, uint64_t a, uint32_t* to, uint32_t n) {
  if (const Place* const p = state().n.load(std::memory_order_relaxed) && on() ? find(pso, a, n) : nullptr; p && p->right.load(std::memory_order_acquire) >= 0) {
    const bool sure = p->right.load(std::memory_order_relaxed) >= kTrust;
    if (o.which) {
      for (uint32_t k = 0; k < n; ++k) to[k] = made_up(o.which, uint32_t((a - p->at.load(std::memory_order_relaxed)) / 4) + k);
      return true;
    }
    ++o.met, o.trusted += sure;
    if (sure && !o.at) o.at = a;
    return sure ? log.take_raw(a, to, n) : log.read(a, to, n);  // (on trial: noted and compared, so the draw waits as ever)
  }
  if (!o.which) return log.read(a, to, n);
  uint32_t there[16];  // (a way the title does not go may lead to nowhere: that is no reason to give the draw up)
  return n <= 16 && log.take_raw(a, there, n) && log.read(a, to, n);
}
template <class Read>
void walk(const Facts& f, const std::array<uint32_t, kUser>& user, const std::array<uint32_t, 16>& mesh_user, const Read& read, std::vector<lg::ScalarDescriptor>& found) {
  const std::span<const uint32_t> own = std::span<const uint32_t>(user).subspan(8, f.user_sgprs - 8);
  found.clear();
  if (f.mesh) lg::scalar_descriptors(*f.scalar[0], 16, mesh_user, read, found);
  else lg::scalar_descriptors(*f.scalar[0], 8, own, read, found);
  lg::scalar_descriptors(*f.scalar[1], 8, own, read, found);
}
bool is_texture(const lg::ScalarDescriptor& x) { return x.dwords == 8 && (x.words[3] >> 28) >= 8 && (x.words[0] | (x.words[1] & 0xFF)); }
// Whether the made-up words alone lead to every texture that the words which stand there now lead to.
bool covers(const Facts& f, const std::array<uint32_t, kUser>& user, const std::array<uint32_t, 16>& mesh_user) {
  if (!f.scalar[0] || !f.scalar[1]) return false;
  std::vector<lg::ScalarDescriptor> found;
  std::vector<uint64_t> has;
  uint32_t which = 0;
  const auto read = [&](uint64_t a, uint32_t* to, uint32_t n) {
    if (which)
      if (const Place* const p = find(f.pso, a, n)) {
        for (uint32_t k = 0; k < n; ++k) to[k] = made_up(which, uint32_t((a - p->at.load(std::memory_order_relaxed)) / 4) + k);
        return true;
      }
    return !(a >> 47) && copy_from_title_raw(to, reinterpret_cast<const void*>(a), n * 4ull);
  };
  for (which = 1; which < kValues; ++which) {
    walk(f, user, mesh_user, read, found);
    for (const auto& x : found) if (is_texture(x)) has.push_back(x.address);
  }
  which = 0, walk(f, user, mesh_user, read, found);
  return std::all_of(found.begin(), found.end(), [&](const auto& x) { return !is_texture(x) || std::find(has.begin(), has.end(), x.address) != has.end(); });
}
double ms_of(uint64_t cycles) {  // (roughly: for the log)
  static const double per_ms = [] {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&a);
    const uint64_t t = __rdtsc();
    do QueryPerformanceCounter(&b); while (b.QuadPart - a.QuadPart < f.QuadPart / 2000);
    return double(__rdtsc() - t) * double(f.QuadPart) / double(b.QuadPart - a.QuadPart) / 1000.0;
  }();
  return double(cycles) / per_ms;
}
void turned_down(uint32_t pso, const char* when) {  // this program's places: waited for from now on
  State& s = state();
  ++s.missed;
  for (Place& p : s.places) if (p.pso.load(std::memory_order_relaxed) == pso) p.right.store(-1, std::memory_order_release);
  log::info("d3d12x: GDK_PLAY_LOOSE_WORDS: pso {}: the words of the chip's lead to a texture that made-up ones do not lead to ({}): it waits for them", pso, when);
}
// (the replaying thread) A draw has read words the chip may still have been writing: `cycles` for it, and the true ones stand there now.
void waited(const Draw& d, const Read& r, uint64_t cycles, bool scalar) {
  if (!on() || cycles < 400'000) return;  // (some 0.15 ms: nobody stood)
  const Facts& f = *d.facts;
  State& s = state();
  if (!scalar || !f.picks || !r.words || r.words > 4) {
    ++s.others, s.other_cycles += cycles, s.other_pso = f.pso, s.other_at = r.at;
    const Place* const p = r.words ? find(f.pso, r.at, r.words) : nullptr;
    s.trusted_waits += p && p->right.load(std::memory_order_relaxed) >= kTrust;
    return;
  }
  ++s.waits, s.cycles += cycles;
  if (Place* const p = find(f.pso, r.at, r.words)) {
    const int32_t right = p->right.load(std::memory_order_relaxed);
    if (right >= kTrust) ++s.trusted_waits;  // (put together before it was trusted)
    if (right < 0 || right >= kTrust) return;
    if (!covers(f, d.user, d.mesh_user)) return turned_down(f.pso, "on trial");
    p->right.store(right + 1, std::memory_order_release);
    if (right + 1 == kTrust) log::info("d3d12x: GDK_PLAY_LOOSE_WORDS: pso {}: {} bytes at 0x{:x} only choose among its textures, {} times out of {}: nobody waits for them any more (this one waited {:.1f} ms)", f.pso, r.words * 4, r.at, kTrust, kTrust, ms_of(cycles));
    return;
  }
  uint32_t k = s.n.load(std::memory_order_relaxed);
  if (k == kPlaces) for (k = 0; k < kPlaces && s.places[k].right.load(std::memory_order_relaxed) >= 0; ++k) {}  // (one that was turned down makes room)
  if (k == kPlaces) return;
  Place& p = s.places[k];
  p.right.store(-1, std::memory_order_release), p.pso.store(f.pso, std::memory_order_relaxed), p.at.store(r.at, std::memory_order_relaxed), p.words.store(r.words, std::memory_order_relaxed);
  p.right.store(0, std::memory_order_release);
  if (k == s.n.load(std::memory_order_relaxed)) s.n.store(k + 1, std::memory_order_release);
  s.programs.fetch_or(1ull << (f.pso & 63), std::memory_order_acq_rel);
  log::info("d3d12x: GDK_PLAY_LOOSE_WORDS: pso {} waited {:.1f} ms for {} bytes at 0x{:x} that its scalar code reads: on trial", f.pso, ms_of(cycles), r.words * 4, r.at);
}
// (the replaying thread) A draw goes without waiting.
void passed(const Draw& d) {
  State& s = state();
  ++s.passed, s.open += replay::compute_may_write(d.loose_at, 4) && !replay::nothing_writes(d.loose_at, 4);
  uint64_t there = 0;
  Place* const p = find(d.facts->pso, d.loose_at, 1);
  const bool same = p && copy_from_title_raw(&there, reinterpret_cast<const void*>(d.loose_at), std::min<size_t>(8, p->words.load(std::memory_order_relaxed) * 4 - size_t(d.loose_at - p->at.load(std::memory_order_relaxed)))) &&
                    there == std::exchange(p->looked_at, there);
  if (++s.turn % kAgain && same) return;
  if (++s.looked; !covers(*d.facts, d.user, d.mesh_user)) turned_down(d.facts->pso, "looked at again");
}
void tell(double seconds) {
  State& s = state();
  if (!on() || (!s.n.load(std::memory_order_relaxed) && !s.others)) return;
  uint32_t trusted = 0;
  for (const Place& p : s.places) trusted += p.right.load(std::memory_order_relaxed) >= kTrust;
  log::info("d3d12x: PLAY MODE: words of the chip's by which draws only choose among textures (GDK_PLAY_LOOSE_WORDS), last {:.0f} s: {} draws did not wait for them, {} of these while the chip still had to write them; {} waited, {:.1f} ms each; "
            "{} of {} places are trusted; looked at again {} times, {} times a texture would have been missing; waits it does nothing for: {}, {:.1f} ms each{}; {} waits for places that are trusted", seconds, s.passed, s.open, s.waits, s.waits ? ms_of(s.cycles) / double(s.waits) : 0.0, trusted, s.n.load(std::memory_order_relaxed), s.looked, s.missed, s.others, s.others ? ms_of(s.other_cycles) / double(s.others) : 0.0,
            s.others ? std::format(" (the last: pso {}, at 0x{:x})", s.other_pso, s.other_at) : std::string(), s.trusted_waits);
  s.others = s.other_cycles = s.trusted_waits = 0;
  s.passed = s.open = s.waits = s.cycles = s.looked = s.missed = 0;
}
}  // namespace loose
