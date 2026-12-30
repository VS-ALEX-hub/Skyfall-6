// (2026-12-25) `gdkcompat vk-lean-stress <seconds> <style> <job>...`: compute programs of the title in their fast form, run outside the game over made-up but valid inputs, to find the
// ones that lose the GPU and what it takes (exec342, exec343: a page fault as the large lighting programs were next). Included by replay.cpp behind lean_exec.inl.
// Every buffer holds 64 KiB of the style's data (0 zeros, 1 small whole numbers, 2 numbers from 0 to 1, 3 both mixed, 4 random words); images are 1 x 1 stand-ins, or with
// GDK_STRESS_IMAGES=1 64 x 64 of random texels. GDK_STRESS_GROUPS=<n>: groups per dispatch (64). GDK_STRESS_WAYS=<digits>: 0 one after the other, 1 the GPU reads the counts,
// 2 side by side, 3 side by side and the GPU reads the counts (the way of the lost batch); all of them in turn without it.
int lean_stress(double seconds, uint32_t style, std::span<const std::filesystem::path> jobs) {
  namespace vc = vkhost::compute;
  using K = lifter::gfx10::LeanBinding;
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (!vkhost::init()) return 3;
  const auto number = [](const char* name, uint32_t other) { const char* v = std::getenv(name); return v && *v ? uint32_t(std::strtoul(v, nullptr, 0)) : other; };
  const uint32_t groups = std::max(1u, number("GDK_STRESS_GROUPS", 64)), seed = number("GDK_STRESS_SEED", 1);
  const bool images = number("GDK_STRESS_IMAGES", 0) != 0;
  const char* const ways = std::getenv("GDK_STRESS_WAYS");
  std::mt19937 rng(seed);
  constexpr uint32_t kSlots = 16, kBytes = 65536;
  const auto fill = [&](vc::Buffer& b) {
    auto* w = static_cast<uint32_t*>(b.map);
    for (size_t k = 0; w && k < b.size / 4; ++k) {
      const float f = float(rng() % 4096) / 4096.0f;
      const uint32_t whole = rng() % 5, real = std::bit_cast<uint32_t>(f);
      w[k] = style == 0 ? 0u : style == 1 ? whole : style == 2 ? real : style == 3 ? (rng() & 1 ? whole : real) : uint32_t(rng());
    }
  };
  std::vector<vc::Buffer> data(kSlots), sinks(4);
  for (auto& b : data) b = vc::make_buffer(kBytes), fill(b);
  for (auto& b : sinks) b = vc::make_buffer(kBytes), fill(b);
  vc::Buffer zeros = vc::make_buffer(kBytes), args = vc::make_buffer(256);
  std::memset(zeros.map, 0, kBytes);
  LeanEmpties empties;
  struct Program {
    ProgramFacts f;
    LeanPso s;
    LeanVariant v;
    uint32_t tag = 0;
    std::vector<std::vector<vc::Direct>> sets;
    std::vector<std::vector<uint32_t>> pushes;
    vc::Buffer wants[3];
  };
  std::deque<Program> ps;
  const bool compile = number("GDK_STRESS_COMPILE", 0) != 0;  // otherwise only what the store has ready
  uint32_t missing = 0;
  std::deque<vc::Image> own;
  for (const auto& job : jobs) {
    Program& p = ps.emplace_back();
    if (!lean_job(job, p.f, p.s, p.v.facts)) return std::printf("%s: not a job, or it has no form\n", job.string().c_str()), 2;
    p.tag = uint32_t(1000 + (&job - jobs.data()));
    const auto t0 = std::chrono::steady_clock::now();
    build_lean(p.v, p.s, p.f, p.tag, compile ? LeanBuild::whole : LeanBuild::look);
    if (!p.v.pipe && !compile) { ++missing, ps.pop_back(); continue; }
    std::printf("%u: %s, %u instructions, program %s: %s in %.1f s\n", p.tag, job.stem().string().c_str(), uint32_t(p.f.instructions), lean_code_key(p.f.container).substr(0, 16).c_str(),
                p.v.pipe ? "ready" : p.v.error.c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::fflush(stdout);
    if (!p.v.pipe) return 4;
    const lifter::gfx10::DescriptorPlan& plan = *p.s.plan;
    lifter::gfx10::DescriptorValues val;
    val.images.resize(plan.images.size()), val.buffers.resize(plan.buffers.size()), val.samplers.resize(plan.samplers.size());
    const std::vector<LeanRange> ranges(plan.buffers.size());
    const std::vector<char> no_image(plan.images.size(), 1);
    const std::vector<int32_t> row_of(plan.images.size(), -1);
    std::vector<LeanOpenView> views;
    for (const K& b : p.v.program.bindings)
      if (b.kind == K::open_floats || b.kind == K::open_uints) {
        const bool u = b.kind == K::open_uints;
        const vc::Image* z = empties.image(lean_image_kind(uint8_t(b.index & 7)), u ? VK_FORMAT_R8G8B8A8_UINT : VK_FORMAT_R8G8B8A8_UNORM, 4, false, nullptr);
        if (!z) return std::printf("no stand-in for an open image of DIM %u\n", b.index), 5;
        for (uint32_t k = 0; k < lifter::gfx10::lean_open_count(b.index, u); ++k) views.push_back({b.index & 7, u, k, z->view});
      }
    const std::vector<VkSampler> samplers(lifter::gfx10::kLeanOpenSamplers, lean_sampler({}, false));
    const std::vector<uint32_t> windows;
    LeanOpen open;
    vc::Buffer sampler_want = vc::make_buffer(1u << 20);
    open.want = vc::make_buffer(1u << 20), open.want_memory = vc::make_buffer(4u << 20);
    for (vc::Buffer* b : {&open.want, &open.want_memory, &sampler_want}) std::memset(b->map, 0, size_t(b->size));
    LeanBound in;
    in.plan = &plan, in.val = &val, in.facts = &p.v.facts, in.ranges = &ranges, in.no_image = &no_image, in.row_of = &row_of, in.views = &views, in.windows = &windows, in.samplers = &samplers;
    in.open_table = in.memory_table = in.sampler_table = &zeros, in.sampler_want = {sampler_want.buffer, sampler_want.offset, sampler_want.size}, in.open = &open, in.empties = &empties;
    std::map<uint32_t, const K*> of;
    for (const K& b : p.v.program.bindings) of[b.binding] = &b;
    for (uint32_t n = 0; n < 8; ++n) {
      std::vector<vc::Direct>& el = p.sets.emplace_back();
      if (const char* why = lean_direct(p.v.program, in, el)) return std::printf("cannot be bound: %s\n", why), 5;
      for (vc::Direct& e : el) {
        const K& b = *of[e.binding];
        if (b.kind == K::uniform_buffer || b.kind == K::storage_buffer) {
          const vc::Buffer& d = plan.buffers[b.index].stored ? sinks[rng() % sinks.size()] : data[rng() % data.size()];
          e.buffer = {d.buffer, d.offset, std::min<VkDeviceSize>(d.size, b.kind == K::uniform_buffer ? lifter::gfx10::kLeanUniformBytes : d.size)};
        } else if (images && b.kind == K::sampled_image) {
          const auto& im = plan.images[b.index];
          const auto [format, bytes] = lean_empty_format(im, p.v.facts.images[b.index], true);
          const uint32_t kind = lean_image_kind(im.dim);
          std::string err;
          vc::Image i = kind == 0 ? vc::make_image(format, 64, 64, 1, kind, bytes, &err) : vc::Image{};
          if (!i.image) continue;
          std::vector<uint8_t> px(size_t(i.bytes()));
          for (auto& x : px) x = uint8_t(rng());
          if (!vc::upload(i, px, &err)) return std::printf("upload: %s\n", err.c_str()), 5;
          e.image.imageView = i.view;
          own.push_back(std::move(i));
        }
      }
      std::vector<uint32_t>& push = p.pushes.emplace_back((p.v.program.push_bytes + 3) / 4, 0u);
      for (uint32_t& w : push) w = style == 0 ? 0u : rng() % 3;
      for (size_t k = 0; k < p.v.program.extras.size(); ++k) {
        const auto& x = p.v.program.extras[k];
        const uint32_t blank[8] = {};
        push[p.v.program.push_user * 4 + k] = x.kind == lifter::gfx10::LeanExtra::buffer_rest ? 0u : x.kind == lifter::gfx10::LeanExtra::thread_count ? ~0u : lean_extra(x, 0, blank, 0u);
      }
    }
    p.wants[0] = std::move(open.want), p.wants[1] = std::move(open.want_memory), p.wants[2] = std::move(sampler_want);  // (they live as long as the sets)
  }
  std::printf("%zu programs, %u not in the store\n", ps.size(), missing), std::fflush(stdout);
  if (ps.empty()) return 4;
  auto* a = static_cast<uint32_t*>(args.map);
  a[0] = groups, a[1] = a[2] = 1;
  vc::ComputeBatch batch;
  std::string err;
  size_t turn = 0;
  std::vector<vc::Buffer> outs(1024);
  for (auto& b : outs) b = vc::make_buffer(64);
  const auto sums = [&] { std::vector<uint32_t> all; for (const auto& b : sinks) all.insert(all.end(), static_cast<const uint32_t*>(b.map), static_cast<const uint32_t*>(b.map) + kBytes / 4); return all; };
  const std::vector<uint32_t> before = sums();
  for (uint32_t way = 0; way < 4; ++way) {
    if (ways && *ways && !std::strchr(ways, int('0' + way))) continue;
    const auto t0 = std::chrono::steady_clock::now();
    uint64_t sent = 0, batches = 0;
    double longest = 0;
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < seconds) {
      const auto t1 = std::chrono::steady_clock::now();
      for (uint32_t k = 0; k < 24; ++k) {
        Program& p = ps[turn++ % ps.size()];
        const size_t n = rng() % p.sets.size();
        vc::IndirectGroups ig;
        ig.args = args.buffer, ig.offset = args.offset, ig.x_scale = p.v.program.split, ig.out = &outs[sent % outs.size()];
        if (way >= 2) batch.title_dispatch(k % 8 == 0);
        const std::span<const uint8_t> push(reinterpret_cast<const uint8_t*>(p.pushes[n].data()), p.v.program.push_bytes);
        if (!batch.add_direct(*p.v.pipe, p.sets[n], push, groups * p.v.program.split, 1, 1, &err, p.tag, way & 1 ? &ig : nullptr)) return std::printf("way %u: %s\n", way, err.c_str()), 6;
        ++sent;
      }
      if (!batch.submit(&err)) return std::printf("way %u, after %llu dispatches: LOST: %s\n%s\n", way, (unsigned long long)sent, err.c_str(), batch.progress().c_str()), 7;
      ++batches, longest = std::max(longest, std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count());
    }
    if (batch.wait(&err) < 0) return std::printf("way %u, after %llu dispatches: LOST: %s\n%s\n", way, (unsigned long long)sent, err.c_str(), batch.progress().c_str()), 7;
    std::printf("way %u (%s%s): %llu dispatches of %u groups in %llu batches, longest %.0f ms\n", way, way & 2 ? "side by side" : "one after the other", way & 1 ? ", counts read by the GPU" : "",
                (unsigned long long)sent, groups, (unsigned long long)batches, longest * 1000);
    for (const auto& t : batch.take_timings()) std::printf("    %u: %.3f ms each (%llu)\n", t.tag, t.ms / double(std::max<uint64_t>(1, t.n)), (unsigned long long)t.n);
    std::fflush(stdout);
  }
  const std::vector<uint32_t> after = sums();
  size_t changed = 0;
  for (size_t k = 0; k < after.size(); ++k) changed += after[k] != before[k];
  std::printf("words the programs changed in the buffers they store to: %zu of %zu\nthe device is still there\n", changed, after.size());
  std::_Exit(0);  // (the pools and programs of this trial need no tidy end)
  return 0;
}
