// play_mode.inl (2026-12-27): GDK_PLAY_MODE=1 (play_mode.h) at work. Included by lean_exec.inl ahead of lean_dispatch, which calls play_dispatch right before it records a dispatch. Off (as it
// stands): no program has a part in it (LeanPso::play), and nothing here runs.
// GDK_PLAY_AB=1: 32 pictures this way, 32 as the title wants them, in turn; the log then says how long both took. GDK_PLAY_MEASURE=0: no picture with the title's own numbers in between (one in 8 s,
// by which the log's line knows what is saved).
bool play_ab() {
  static const bool on = [] { const char* v = std::getenv("GDK_PLAY_AB"); return v && *v == '1'; }();
  return on;
}
const play::Switches& play_switches() {
  static const play::Switches s = play::switches([](const char* n) -> const char* { return std::getenv(n); });
  return s;
}
bool play_has(const play::Switches& s, uint32_t group) { return group == play::kProbes ? s.is[play::kBounce] || s.is[play::kLayers] : s.is[group == play::kMirrors ? play::kScreen : play::kCache] != 0; }
// Which part a program has with these switches.
play::Part play_part(const play::Switches& s, std::string_view key) { return s.any() ? play::part_of(key) : play::Part::none; }
struct PlayBlock {  // a copy of settings of the title's with other numbers in it, made by the chip in the order of its work
  uint64_t of = 0;  // where the title's stand
  uint32_t bytes = 0;
  bool good = false;
  std::vector<play::Word> words;
};
struct PlayCount { uint32_t slot; uint64_t ticket; uint32_t group; bool titles; };
struct PlayState {
  std::array<play::Turn, play::kGroups> turn;
  std::array<play::Counted, play::kGroups> counted;
  std::array<bool, play::kGroups> off{};        // GDK_PLAY_AB: this picture as the title wants it
  std::array<uint32_t, play::kGroups> pictures{}, rays{};  // since the last line: moves of its turn, dispatches of its ray program
  std::array<std::pair<uint32_t, uint32_t>, play::kGroups> program{};  // its ray program: pipeline, SPIR-V bytes
  PlayBlock probes, mirrors;
  vkhost::compute::Buffer copy;                 // kMostBytes each
  bool fewer = false;                           // the program that places the further probes was told fewer layers in this picture
  bool sorted = true;                           // ... and the one that sorts their hits came behind it
  bool chosen = false;                          // ... and the one that chooses the rays did: a second one belongs to another picture, and its settings are copied anew
  bool layers_gone = false;                     // it did not once: from then on all layers
  std::array<uint32_t, 4> asked{}, given{};     // places to light anew: rays and light of the first cache, of the second
  uint32_t copies = 0;
  std::deque<PlayCount> waiting;
  uint64_t told_at = 0, present = 0, presents = 0;
  int64_t present_at = 0;
  std::array<std::vector<float>, 2> ms;         // GDK_PLAY_AB: pictures as the title wants them, and with play mode
  bool said = false;
} g_play;  // (g_lock)

// The bindings of `program` that stand for the settings at `base` go to the copy: `el` as lean_direct left it. How many.
uint32_t play_rebind(const lifter::gfx10::LeanProgram& program, const lifter::gfx10::DescriptorPlan& plan, std::span<const LeanRange> ranges, uint64_t base, VkBuffer to, VkDeviceSize at, VkDeviceSize bytes,
                     std::span<vkhost::compute::Direct> el) {
  using K = lifter::gfx10::LeanBinding;
  uint32_t n = 0;
  for (const K& b : program.bindings) {
    if ((b.kind != K::uniform_buffer && b.kind != K::storage_buffer) || b.index >= ranges.size() || b.index >= plan.buffers.size()) continue;
    if (plan.buffers[b.index].stored || plan.buffers[b.index].found || !ranges[b.index].bytes || ranges[b.index].base != base) continue;
    for (vkhost::compute::Direct& e : el)
      if (e.binding == b.binding && !e.element && e.buffer.buffer) e.buffer = {to, at, std::min<VkDeviceSize>(e.buffer.range, bytes)}, ++n;
  }
  return n;
}
// `bytes` from the title's settings into the copy, then the other numbers over them; `rest`: how far into the copy the settings begin.
// (Constants are read through a cache of their own, and the batch's small barriers do not name it. The barrier ahead of the first add_update is for everything, so the copied words are seen; the other
// numbers behind it are the same in every picture.)
bool play_copy(vkhost::compute::ComputeBatch& batch, VkBuffer from, VkDeviceSize from_at, VkDeviceSize bytes, VkBuffer to, VkDeviceSize to_at, uint32_t rest, std::span<const play::Word> words, std::string* error) {
  if (!batch.add_copy(from, from_at, to, to_at, bytes, error)) return false;
  for (const play::Word& w : words)
    if (rest + w.at + 4 > bytes || !batch.add_update(to, to_at + rest + w.at, &w.value, 4, error)) return false;
  return true;
}
void play_look_at_counts() {
  PlayState& p = g_play;
  while (!p.waiting.empty() && p.waiting.front().ticket <= g_cbatch->last_ticket() && g_cbatch->ticket_done(p.waiting.front().ticket)) {
    const PlayCount c = p.waiting.front();
    p.waiting.pop_front();
    uint32_t g[3];
    std::memcpy(g, static_cast<const uint8_t*>(g_lean_counts.map) + size_t(c.slot) * 16, sizeof g);
    if (g[0] > 65535 || g[1] > 65535 || g[2] > 65535) continue;
    (c.titles ? p.counted[c.group].titles : p.counted[c.group].ours) += uint64_t(g[0]) * g[1] * g[2];
  }
}
void play_tell(uint64_t now) {
  PlayState& p = g_play;
  const play::Switches& s = play_switches();
  std::string t;
  double saved = 0;
  for (uint32_t g = 0; g < play::kGroups; ++g) {
    if (!p.pictures[g] || !play_has(s, g)) continue;
    const play::Counted& c = p.counted[g];
    t += std::format("; {}: ", play::kGroupName[g]);
    if (!c.whole()) { t += "not measured"; continue; }
    const double each = p.program[g].first ? g_cbatch->indirect_ms(p.program[g].first, p.program[g].second) : -1.0, share = c.share();
    t += std::format("{:.0f} groups of rays in a picture where the title's numbers gave {:.0f} right behind it ({:.0f} %)", double(c.ours) / c.n_ours, double(c.titles) / c.n_titles, share * 100);
    if (each > 0 && share > 0.02 && share < 1) {
      const double ms = each * p.rays[g] / p.pictures[g] * (1 / share - 1);
      saved += ms, t += std::format(", some {:.1f} ms a picture of its ray program less", ms);
    }
  }
  if (s.is[play::kCache]) {
    t += "; old places lit anew, rays and light of both caches:";
    for (size_t k = 0; k < p.asked.size(); ++k) t += std::format(" {} instead of {}{}", p.given[k], p.asked[k], k + 1 < p.asked.size() ? "," : "");
  }
  if (play_ab()) {
    const auto middle = [](std::vector<float>& v) { std::sort(v.begin(), v.end()); return v.empty() ? 0.0f : v[v.size() / 2]; };
    t += std::format("; in turns of 32 pictures: with it {:.1f} ms a picture ({}), as the title wants it {:.1f} ({})", middle(p.ms[1]), p.ms[1].size(), middle(p.ms[0]), p.ms[0].size());
  }
  log::info("replay: PLAY MODE, last {:.0f} s, {} pictures (rays {}, layers {}, places {} %, screen {} %; 0: the title's own): about {:.1f} ms of the ray programs a picture less, estimated, and what they meet need not be shaded{}{}",
            double(now - p.told_at) / 1000, p.presents, s.is[play::kBounce], p.layers_gone ? 0 : s.is[play::kLayers], s.is[play::kCache], s.is[play::kScreen], saved, t, p.copies ? "" : "; the settings were not found");
  p.told_at = now, p.presents = 0, p.copies = 0, p.pictures = {}, p.rays = {}, p.counted = {};
  p.ms[0].clear(), p.ms[1].clear();
}
void play_tick() {
  PlayState& p = g_play;
  const uint64_t now = GetTickCount64(), shown = vkhost::present::presented();
  if (!p.said) {
    p.said = true, p.told_at = now;
    const play::Switches& s = play_switches();
    log::warn("replay: GDK_PLAY_MODE: a cheaper, softer light, NOT the title's own picture: some {} rays a probe beyond the 40 that always go, {} layers of probes, {} % of the old places lit anew a picture, {} % of reflections from "
              "the last picture where it shows them (0: as the title wants it)", s.is[play::kBounce], s.is[play::kLayers], s.is[play::kCache], s.is[play::kScreen]);
  }
  if (shown != p.present) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t), QueryPerformanceFrequency(&f);
    const uint64_t n = shown > p.present ? shown - p.present : 1;
    if (p.present && play_ab() && shown % 32 >= 4 && shown / 32 == p.present / 32 && p.ms[0].size() + p.ms[1].size() < 4096)
      for (uint64_t k = 0; k < n; ++k) p.ms[shown / 32 & 1].push_back(float(double(t.QuadPart - p.present_at) * 1e3 / double(f.QuadPart) / double(n)));
    if (p.present) p.presents += n;
    p.present = shown, p.present_at = t.QuadPart;
  }
  play_look_at_counts();
  const bool between = std::any_of(p.turn.begin(), p.turn.end(), [](const play::Turn& t) { return t.is != play::Turn::Is::ours; });  // (one of a pair is counted, or its counts are on their way)
  if (now - p.told_at >= 10000 && ((!between && p.waiting.empty()) || now - p.told_at >= 15000)) play_tell(now);
}
// A new picture for one group of programs, at the first of them.
void play_move(play::Group g) {
  PlayState& p = g_play;
  play::Turn& t = p.turn[g];
  p.off[g] = play_ab() && !(vkhost::present::presented() / 32 & 1);
  ++p.pictures[g];
  static const bool measure = [] { const char* v = std::getenv("GDK_PLAY_MEASURE"); return !(v && *v == '0'); }();
  if (p.off[g] || !measure || !play_has(play_switches(), g)) { t.is = play::Turn::Is::ours; return; }
  t.move(GetTickCount64(), 8000);
  if (t.is == play::Turn::Is::ours_counted) ++p.counted[g].n_ours;
  if (t.is == play::Turn::Is::titles_counted) ++p.counted[g].n_titles;
}
// Right before a dispatch is recorded: `el` and `push` are what the title wants; some programs get another number in one place of them.
void play_dispatch(const Dispatch& d, play::Part part, uint32_t spirv_bytes, const std::array<uint32_t, 32>& user, const lifter::gfx10::DescriptorPlan& plan, std::span<const LeanRange> ranges,
                   const lifter::gfx10::LeanProgram& program, std::vector<vkhost::compute::Direct>& el, std::array<uint32_t, 64>& push) {
  using play::Part;
  namespace gva = vkhost::gpuva;
  PlayState& p = g_play;
  const play::Switches& s = play_switches();
  play_tick();
  play::Group g = play::kProbes;
  switch (part) {
    case Part::places:
      if (p.fewer && p.chosen && !p.sorted && !p.layers_gone) {  // (the layers above would keep what earlier rays met, and somebody else reads it)
        p.layers_gone = true;
        log::warn("replay: PLAY MODE: the program that sorts what the rays met did not come behind the one that places the probes: all layers of probes from now on");
      }
      play_move(play::kProbes), p.fewer = false, p.sorted = false, p.chosen = false, p.probes.good = false;
      break;
    case Part::choice: case Part::choice2: g = part == Part::choice ? play::kPlaces : play::kPlaces2; if (play::rays_list(part, user[6])) play_move(g); break;
    case Part::cache_rays: g = play::kPlaces; break;
    case Part::cache2_rays: g = play::kPlaces2; break;
    case Part::mirror: g = play::kMirrors, play_move(play::kMirrors), p.mirrors.good = false; break;
    case Part::mirror_rays: g = play::kMirrors; break;
    default: break;
  }
  const bool titles = p.off[g] || p.turn[g].is == play::Turn::Is::titles_counted;
  if (part == Part::bounce_rays || part == Part::cache_rays || part == Part::cache2_rays || part == Part::mirror_rays) {  // how many rays it came to
    ++p.rays[g], p.program[g] = {d.pso_id, spirv_bytes};
    if (!p.off[g] && p.turn[g].is != play::Turn::Is::ours) {
      const uint64_t direct = uint64_t(d.groups[0]) * d.groups[1] * d.groups[2];
      if (!d.gpu_args) (titles ? p.counted[g].titles : p.counted[g].ours) += direct;
      else if (const int32_t slot = p.waiting.size() < 64 ? lean_copy_counts(d.gpu_args) : -1; slot >= 0) p.waiting.push_back({uint32_t(slot), g_cbatch->last_ticket() + 1, uint32_t(g), titles});
    }
  }
  if (part == Part::hits) p.sorted = true;
  if (part == Part::rays && std::exchange(p.chosen, true)) p.probes.good = false;
  if (part == Part::choice || part == Part::choice2) {
    if (program.push_user * 4 <= 7) return;
    const uint32_t n = play::fewer_places(s, user[7]), k = (part == Part::choice ? 0 : 2) + (play::rays_list(part, user[6]) ? 0 : 1);
    if (!titles) push[7] = n;
    p.asked[k] = user[7], p.given[k] = n, ++p.copies;
    return;
  }
  play::Settings at;
  if (titles || !play::settings_of(part, at)) return;
  const bool mirror = g == play::kMirrors;
  PlayBlock& b = mirror ? p.mirrors : p.probes;
  uint32_t w[4];
  uint64_t base = 0, bytes = 0;
  const uint64_t table = user[4 + at.table];
  if (!table || !read_title(w, table + at.at, sizeof w) || !vsharp_range(w, base, bytes)) return;
  if (!b.good || b.of != base) {  // the first of them in this picture
    if (!mirror && part == Part::hits) return;  // (not placed with fewer layers)
    std::array<uint32_t, play::kMostBytes / 4> is{};
    b.words.clear(), b.of = base, b.good = false;
    const uint32_t rest = uint32_t(base & 63), need = mirror ? play::kMirrorBytes : play::kProbeBytes;
    if (bytes < need || rest + need > play::kMostBytes || !read_title(is.data(), base, need)) return;
    b.words = mirror ? play::mirror_words(s, std::span(is).first(need / 4)) : play::probe_words(s, std::span(is).first(need / 4));
    if (p.layers_gone) std::erase_if(b.words, [](const play::Word& x) { return x.at == 0x1f4; });
    if (b.words.empty()) return;
    const VkBuffer from = gva::segment_buffer(uint32_t(base >> 32));
    if (!p.copy.buffer) p.copy = vkhost::compute::make_buffer(2 * play::kMostBytes);
    if (!from || !p.copy.buffer) return;
    b.bytes = uint32_t(std::min<uint64_t>((rest + bytes + 3) & ~3ull, play::kMostBytes));
    if (std::string e; !play_copy(*g_cbatch, from, (base & 0xFFFFFFFFull) - rest, b.bytes, p.copy.buffer, mirror ? play::kMostBytes : 0, rest, b.words, &e))
      return log::warn("replay: PLAY MODE: the settings at 0x{:x} were not copied: {}", base, e);
    b.good = true, ++p.copies;
  }
  const bool layers = std::any_of(b.words.begin(), b.words.end(), [](const play::Word& x) { return x.at == 0x1f4; });
  if ((part == Part::places && !layers) || (part == Part::hits && !p.fewer)) return;
  const uint32_t n = play_rebind(program, plan, ranges, base, p.copy.buffer, mirror ? play::kMostBytes : 0, b.bytes, el);
  if (part == Part::places) p.fewer = n != 0;
  if (part == Part::hits && !n) p.layers_gone = true;
  if (static uint32_t told = 0; !n && told++ < 8) log::warn("replay: PLAY MODE: pso {} does not name its settings at 0x{:x} the way that was expected: it keeps the title's", d.pso_id, base);
}
