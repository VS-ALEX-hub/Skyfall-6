// rest_small.inl (2026-12-28, memory), a part of lean_draw.inl: rest_small.h at work, once a second on the replaying thread, and the line of the log that shows it and what the process's memory is.
std::string memory_by_kind(uint64_t held) {
  const auto mib = [](uint64_t b) { return b >> 20; };
  const auto own = vkhost::compute::held_now();
  uint64_t used = 0, budget = 0;
  if (vkhost::ready()) vkhost::memory_budget(used, budget);
  const uint64_t shown = vkhost::gpuva::lazy_bytes(), known = shown + own.images + own.buffers, other = used > known ? used - known : 0, title = xmem::late_used();
  const uint64_t named = own.images + own.buffers + other + title;
  return std::format("private memory {} MiB: images {}, buffers {}, programs and lists of the driver's in graphics memory {}, the title's large blocks {}, all the rest (heaps: the driver's programs and our tables; the title's program and sound) {}",
                     mib(held), mib(own.images), mib(own.buffers), mib(other), mib(title), mib(held - std::min(held, named)));
}
void rest_small_programs(uint64_t now, uint64_t held, size_t busy = ~size_t(0)) {  // busy: (selftest-park) so many programs of dispatches ran in the last three seconds
  namespace rs = rest_small;
  const rs::Rules& r = rs::rules();
  rs::State& s = rs::state();
  const bool tell = now - s.told >= 10000;
  if (!r.above && !tell) return;
  const uint64_t over = r.above && held > r.above ? held - r.above : 0, want = world::held() ? 0 : over;  // (world_pause.h: a menu over the world, or the world is just back: nothing of it goes, by whatever rule)
  s.hurried = over > r.hurry;
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<rs::Form> all;
  rs::Awake draws;
  for (const LeanDrawVariant* v : g_draw_forms) {
    if (v->asleep || !v->ready.load(std::memory_order_acquire) || !v->pipe) continue;
    ++draws.n, draws.bytes += v->pipe->code_bytes;
    if (v->pipe->code_bytes >= r.least && v->pipe->code_bytes < r.below) all.push_back({v->used, v->pipe->code_bytes, v, true});
  }
  const rs::Awake others = replay::small_forms(all, now, r);
  if (busy == ~size_t(0)) busy = others.busy;
  s.look(now, busy, r);  // (also while there is room: the seconds count from the last use on)
  std::erase_if(all, [&](const rs::Form& f) { return !s.may_rest(f, now, r); });
  const size_t may = all.size();
  uint64_t may_bytes = 0;
  for (const auto& f : all) may_bytes += f.bytes;
  if (want) {
    std::vector<const void*> dispatches;
    for (const rs::Form& f : rs::choose(std::move(all), want, r.most)) {
      s.away.insert(f.at), ++s.gone, s.gone_bytes += f.bytes;
      if (!f.draw) { dispatches.push_back(f.at); continue; }
      auto* const v = const_cast<LeanDrawVariant*>(static_cast<const LeanDrawVariant*>(f.at));  // (as rest_idle_forms does)
      v->ready.store(false, std::memory_order_release), v->asleep = true, v->others = false;
      if (v->pipe.use_count() == 1) v->pipe->idle = true;
      v->pipe.reset();
    }
    if (!dispatches.empty()) replay::rest_small_forms(dispatches);
    // What was made ahead in the menus and nothing has asked for in all that time (214 programs at the end of those two hours, 221 after the first 36 minutes) is needed least of all.
    static const uint64_t begun = now;
    if (now - begun > 900000)
      if (const auto [n, bytes] = replay::drop_unasked_small(r.most, want, r); n) s.unasked += n, s.unasked_bytes += bytes;
  }
  s.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (!tell) return;
  s.told = now;
  log::info("d3d12x: {}", memory_by_kind(held));
  log::info("d3d12x: small programs at rest (GDK_FORMS_SMALL_MB {}): {} away now, {} let go so far ({} MiB of code, {:.0f} ms in all), {} came back ({:.1f} ms each, at most {:.0f} ms in one second of the last ten; {} times more than 400, all wait longer since; {} could not be had); {} made ahead and never asked for went ({} MiB); awake: {} of "
            "draws ({} MiB of code), {} of dispatches ({} MiB); {} of all ({} MiB) are small and unused for {} s of the scene{}; {} programs of dispatches ran in the last 3 s{}, the scene stood still for {} s so far, which do not count",
            r.above >> 20, s.away.size(), s.gone, s.gone_bytes >> 20, s.ms, s.returned, s.returned_ms / double(std::max<uint64_t>(1, s.returned)), s.worst_ms, s.bursts, s.lost, s.unasked, s.unasked_bytes >> 20, draws.n, draws.bytes >> 20, others.n, others.bytes >> 20, may,
            may_bytes >> 20, s.patience(nullptr, r) / 1000, want ? "" : over ? ": they stay, a menu stands over the world or did 15 s ago (GDK_PAUSE_KEEP)" : r.above ? ": they stay, there is room" : ": they stay (switched off)", busy, busy < r.few ? " (it stands still)" : "", s.still_ms / 1000);
  s.worst_ms = 0;
}
void rest_small_tick(uint64_t now) {  // every picture; also with GDK_FORMS_REST_MB=0, which is the large ones' switch
  static uint64_t next = 0;
  if (now < next) return;
  next = now + 1000;
  PROCESS_MEMORY_COUNTERS_EX pm{};
  if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm)) rest_small_programs(now, uint64_t(pm.PrivateUsage));
}
