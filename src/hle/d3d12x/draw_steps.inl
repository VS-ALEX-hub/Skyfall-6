// draw_steps.inl (2026-12-26): what the parts of a draw cost the processor, told as lean_exec.inl tells it for the dispatches: a line every 4,096 draws ("a draw, us each of the last
// 4096"). A part is the time since the mark before it; a mark takes some 8 ns. With GDK_REPLAY_PROFILE or GDK_FRAME_COSTS. One thread replays at a time. Included by d3d12x.cpp.
enum class DrawStep : uint32_t {
  state, indices, tables, picks, args, targets, descriptors, buffers, wishes, writers, order, arena, list, rows, views, variant, bind, surface, mesh, depth, batch, after, count
};
constexpr const char* kDrawSteps[] = {"program and state", "indices", "root tables", "T#s of scalar code", "arguments", "targets", "descriptors", "buffers", "wishes", "writers of its textures", "order",
                                      "arena", "texture list", "rows", "views", "variant", "binding", "surface", "mesh program", "depth and pass", "batch", "sent and freed"};
static_assert(std::size(kDrawSteps) == size_t(DrawStep::count));
struct DrawSteps {
  static inline std::atomic<uint64_t> spent[size_t(DrawStep::count)] = {};  // (2026-12-29, split_draws.inl: the parts up to "arguments" are the first thread's, the others of whoever plays the draw)
  static inline thread_local uint64_t last = 0;  // the mark before this one, 0: off
  static inline uint64_t draws = 0;
  // (2026-12-29)... and apart from the others those of draws with a list of textures nobody had seen: a line every ten seconds
  static inline thread_local bool whole = false, fresh = false;  // all parts of the draw at hand are this thread's; ahead::new_list
  static inline thread_local std::array<uint64_t, size_t(DrawStep::count)> began{};
  static inline std::array<uint64_t, size_t(DrawStep::count)> first{};
  static inline uint64_t firsts = 0;
  static inline double ticks_us = 0;
  static void begin() {
    static const bool on = profile_on() || frame_costs_on();
    last = on ? __rdtsc() : 0;
    whole = on, fresh = false;
    if (on) for (size_t k = 0; k < began.size(); ++k) began[k] = spent[k].load(std::memory_order_relaxed);
  }
  static void tell_firsts() {
    if (!firsts || ticks_us <= 0) return;
    std::string t;
    double all = 0;
    for (size_t k = 0; k < first.size(); ++k) {
      const double us = double(first[k]) / ticks_us / double(firsts);
      t += std::format("{} {} {:.1f}", k ? "," : "", kDrawSteps[k], us), all += us;
    }
    log::info("d3d12x: a draw with a list of T#s nobody had seen, us each of the last {}: {:.1f} in all:{}", firsts, all, t);
    first = {}, firsts = 0;
  }
  static void part(DrawStep k) {
    if (!last) return;
    const uint64_t now = __rdtsc();
    spent[size_t(k)].store(spent[size_t(k)].load(std::memory_order_relaxed) + (now - last), std::memory_order_relaxed), last = now;
  }
  static void end() {  // of a draw that went the whole way
    if (!last) return;
    part(DrawStep::after);
    if (std::exchange(fresh, false) && whole) {
      ++firsts;
      for (size_t k = 0; k < first.size(); ++k) first[k] += spent[k].load(std::memory_order_relaxed) - began[k];
    }
    constexpr uint64_t kEvery = 4096;
    if (++draws % kEvery) return;
    static const double per_us = [] {  // time stamp ticks per microsecond
      LARGE_INTEGER f, a, b;
      QueryPerformanceFrequency(&f), QueryPerformanceCounter(&a);
      const uint64_t t0 = __rdtsc();
      do QueryPerformanceCounter(&b); while (double(b.QuadPart - a.QuadPart) < double(f.QuadPart) * 0.002);
      return double(__rdtsc() - t0) / (double(b.QuadPart - a.QuadPart) / double(f.QuadPart) * 1e6);
    }();
    ticks_us = per_us;
    std::string t;
    double all = 0;
    for (size_t k = 0; k < std::size(kDrawSteps); ++k) {
      const double us = double(spent[k].exchange(0)) / per_us / double(kEvery);
      t += std::format("{} {} {:.1f}", k ? "," : "", kDrawSteps[k], us), all += us;
    }
    const vkhost::compute::DrawTicks b = std::exchange(vkhost::compute::draw_ticks(), vkhost::compute::DrawTicks{});
    log::info("d3d12x: a draw, us each of the last {}: {:.1f} in all:{} (of the batch and the mesh program: descriptor sets taken {:.1f}, written {:.1f})", kEvery, all, t,
              double(b.taken) / per_us / double(kEvery), double(b.written) / per_us / double(kEvery));
  }
};
