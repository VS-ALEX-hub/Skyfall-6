// play_mode_check.inl (2026-12-27; play_mode_test.inl, a part of selftest-park): what is wrong with GDK_PLAY_MODE; empty: nothing. Included by replay.cpp.
std::string play_mode_check() {
  namespace vc = vkhost::compute;
  using lifter::gfx10::LeanBinding;
  std::string wrong;
  const auto say = [&](bool ok, const char* what) { if (!ok) wrong += std::format(" {};", what); };
  const auto with = [](std::vector<std::pair<std::string_view, const char*>> is) {
    return play::switches([is](std::string_view n) -> const char* { for (const auto& [k, v] : is) if (k == n) return v; return nullptr; });
  };
  using List = std::array<uint32_t, play::kLevers>;
  // the switches
  const play::Switches none = with({}), all = with({{"GDK_PLAY_MODE", "1"}});
  say(!none.any() && !with({{"GDK_PLAY_MODE", "0"}}).any() && !with({{"GDK_PLAY_MODE", ""}}).any(), "it is not off by itself");
  say(all.is == List{16, 1, 50, 100}, "GDK_PLAY_MODE=1 does not turn on all of it");
  say(with({{"GDK_PLAY_MODE", "1"}, {"GDK_PLAY_LAYERS", "0"}}).is == List{16, 0, 50, 100}, "one part of it cannot be turned off");
  say(with({{"GDK_PLAY_BOUNCE", "40"}}).is == List{40, 0, 0, 0} && with({{"GDK_PLAY_CACHE", "1"}}).is == List{0, 0, 50, 0} && with({{"GDK_PLAY_LAYERS", "4"}}).is == List{}, "one part of it alone");
  // off: none of the title's programs takes part, so lean_dispatch never comes here
  for (const auto& [key, part] : play::kParts) {
    say(play_part(none, key) == play::Part::none, "off, a program takes part all the same");
    say(play_part(all, std::string(key) + "0123456789") == part, "a program that should take part does not");
  }
  say(play_part(all, "a1bd3648e67b2e53") == play::Part::none && play_part(all, "") == play::Part::none, "another program takes part");
  // the numbers, on settings as they stood in a recorded picture
  std::vector<uint32_t> probes(play::kProbeBytes / 4, 7u), mirrors(play::kMirrorBytes / 4, 7u);
  probes[0x40 / 4] = 40, probes[0x44 / 4] = 23, probes[0x48 / 4] = 32, probes[0x1c0 / 4] = 117760, probes[0x1f4 / 4] = 4;
  mirrors[0] = std::bit_cast<uint32_t>(640.0f), mirrors[0x2fc / 4] = std::bit_cast<uint32_t>(0.75f);
  const auto words = play::probe_words(all, probes);
  say(words.size() == 2 && words[0].at == 0x1c0 && words[0].value == 4096 && words[1].at == 0x1f4 && words[1].value == 1, "the numbers for the probes");
  say(play::probe_words(none, probes).empty() && play::mirror_words(none, mirrors).empty() && play::fewer_places(none, 256) == 256, "off, a number changes");
  const auto screen = play::mirror_words(all, mirrors);
  say(screen.size() == 1 && screen[0].at == 0x2fc && std::bit_cast<float>(screen[0].value) == 1.0f, "the number for the reflections");
  say(play::fewer_places(all, 256) == 128 && play::fewer_places(all, 1) == 1 && play::fewer_places(all, 0) == 0 && play::fewer_places(all, ~0u) == ~0u, "the number of places");
  say(play::rays_list(play::Part::choice, 1) && !play::rays_list(play::Part::choice, 0) && play::rays_list(play::Part::choice2, 12) && !play::rays_list(play::Part::choice2, 13), "whose list it is");
  for (const auto& [at, value] : {std::pair{0x40u, 0u}, {0x44u, 5000u}, {0x1c0u, 3u}, {0x1f4u, 0u}}) {
    auto other = probes;
    other[at / 4] = value;
    say(play::probe_words(all, other).empty(), "settings that are none get other numbers");
  }
  say(play::probe_words(all, std::span(probes).first(100)).empty() && play::mirror_words(all, probes).empty(), "settings that are too short, or somebody else's, get other numbers");
  // one picture in a while with the title's numbers, right behind one with ours
  play::Turn turn;
  std::string order;
  for (uint64_t at : {1000, 1300, 1600, 1900, 9000, 9601, 9900}) turn.move(at, 8000), order += turn.is == play::Turn::Is::ours ? 'o' : turn.is == play::Turn::Is::ours_counted ? 'c' : 't';
  say(order == "ctoooct", "the turns of the measuring");
  // which bindings go to the copy: those of the settings, read only; nothing else moves
  lifter::gfx10::LeanProgram program;
  lifter::gfx10::DescriptorPlan plan;
  plan.buffers.resize(4), plan.buffers[2].stored = true;
  const std::vector<LeanRange> ranges = {{0x9f41bc300, 544}, {0x9f41bc300, 544}, {0x9f41bc300, 544}, {0x9f7a0fa60, 832}};
  program.bindings = {{LeanBinding::uniform_buffer, 0, 0}, {LeanBinding::storage_buffer, 1, 1}, {LeanBinding::storage_buffer, 2, 2}, {LeanBinding::uniform_buffer, 3, 3}, {LeanBinding::sampled_image, 4, 0}};
  const auto title = reinterpret_cast<VkBuffer>(uintptr_t(0x100)), ours = reinterpret_cast<VkBuffer>(uintptr_t(0x200));
  std::vector<vc::Direct> el(5);
  for (uint32_t k = 0; k < 5; ++k) el[k].binding = k, el[k].buffer = {k < 4 ? title : VK_NULL_HANDLE, 64 * k, 544};
  const auto was = el;
  const uint32_t n = play_rebind(program, plan, ranges, 0x9f41bc300, ours, 1024, 512, el);
  bool right = n == 2;
  for (uint32_t k = 0; k < 5; ++k) {
    const auto& [buffer, offset, range] = el[k].buffer;
    right &= k < 2 ? buffer == ours && offset == 1024 && range == 512 : buffer == was[k].buffer.buffer && offset == was[k].buffer.offset && range == was[k].buffer.range;
  }
  say(right && play_rebind(program, plan, ranges, 0x123400, ours, 0, 512, el) == 0, "which bindings go to the copy");
  // the copy itself, by the chip: the title's bytes with the other numbers over them, and the title's own as they were
  vc::Buffer from = vc::make_buffer(2048), to = vc::make_buffer(2048);
  if (!from.map || !to.map) return wrong + " no memory for the copy;";
  auto* const f = static_cast<uint32_t*>(from.map);
  for (uint32_t k = 0; k < 512; ++k) f[k] = k * 0x9E3779B1u;
  const std::vector<uint32_t> before(f, f + 512);
  vc::ComputeBatch batch;
  std::string e;
  const uint32_t rest = 32;
  if (!play_copy(batch, from.buffer, 256, 576, to.buffer, 1024, rest, words, &e) || batch.flush(&e) < 0) return wrong + " the copy was not made: " + e + ";";
  const auto* const t = static_cast<const uint32_t*>(to.map);
  bool same = true;
  for (uint32_t k = 0; k < 576 / 4; ++k) {
    uint32_t want = before[256 / 4 + k];
    for (const play::Word& w : words) if ((rest + w.at) / 4 == k) want = w.value;
    same &= t[1024 / 4 + k] == want;
  }
  say(same, "the copy is not the title's settings with the other numbers");
  say(std::equal(before.begin(), before.end(), f), "the title's settings were changed");
  return wrong;
}
