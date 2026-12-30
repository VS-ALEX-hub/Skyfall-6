  // chip_waits_test.inl (2026-12-29), a part of selftest_park: which counts the chip may read (ComputeBatch::counts_for), sets of the old form beside counted ones, reads that passed the tree builder, Signals.
  if (vkhost::backend() == vkhost::Backend::vulkan) {
    namespace vc = vkhost::compute;
    std::string err;
    std::unique_ptr<vc::Pipeline> pipe, old_form;
    try {
      const auto words = [](const auto& b) { return std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(b.data()), b.size() / 4); };
      const auto spv = gfx::ShaderCompiler::spirv().compile("struct P { uint at, value, loops, b; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer d;\n"
                                                            "[numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { uint was, x = id.x; for (uint k = 0; k < p.loops; ++k) x = x * 1664525u + 1013904223u;\n"
                                                            "  d.InterlockedAdd(p.at * 4, p.value + (x == 0x12345678u && p.loops ? 1 : 0), was); }\n", L"main", L"cs_6_6");
      pipe = vc::create(words(spv), "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &err);
      const auto old = gfx::ShaderCompiler::spirv().compile("[[vk::binding(0, 0)]] RWByteAddressBuffer d;\n[numthreads(1, 1, 1)] void main() { uint was; d.InterlockedAdd(200, 1, was); }\n", L"main", L"cs_6_6");
      old_form = vc::create(words(old), "main", {{0, vc::BindingType::storage_buffer}}, 0, 0, &err);
    } catch (const std::exception& e) {
      err = e.what();
    }
    check(pipe && old_form, "prices of counts: the programs of the test " + err.substr(0, 200));
    if (pipe && old_form) {
      constexpr uint32_t kLarge = 990001, kBeside = 990002, kHeavy = 990003, kFresh = 990004, kMany = 990005;
      pipe->cs_bytes = 372000;  // as a program of 7,000 instructions: 2.27 ms a group by its size
      vc::Buffer data = vc::make_buffer(4096), args = vc::make_buffer(4096), out = vc::make_buffer(256 * 64);
      std::memset(data.map, 0, 4096), std::memset(args.map, 0, 4096);
      std::vector<vc::Buffer> counts;
      for (uint32_t k = 0; k < 256; ++k) counts.push_back(vc::view_buffer(out.buffer, out.offset + k * 64, 64)), counts.back().map = static_cast<uint8_t*>(out.map) + k * 64;
      const auto word = [&](uint32_t at) { return static_cast<const uint32_t*>(data.map)[at]; };
      const auto of = [&](uint32_t slot, uint32_t groups) { const uint32_t g[3] = {groups, 1, 1}; std::memcpy(static_cast<uint8_t*>(args.map) + slot * 16, g, sizeof g); };
      bool ok = true;
      uint32_t nth = 0;
      const auto add = [&](vc::ComputeBatch& b, uint32_t tag, uint32_t at, uint32_t groups, bool counted, uint32_t slot = 0) {
        const vc::Direct bound{0, vc::BindingType::storage_buffer, {data.buffer, data.offset, 4096}};
        const uint32_t push[4] = {at, 1, 0, 0};
        vc::IndirectGroups ig;
        ig.args = args.buffer, ig.offset = args.offset + slot * 16, ig.out = &counts[nth++ % 256];
        b.title_dispatch(false);
        ok = b.add_direct(*pipe, {&bound, 1}, {reinterpret_cast<const uint8_t*>(push), 16}, counted ? 1 : groups, 1, 1, &err, tag, counted ? &ig : nullptr) && ok;
      };
      const auto go = [&](vc::ComputeBatch& b) { ok = b.submit(&err) && b.wait(&err) >= 0 && ok; };
      for (const int way : {1, 0}) {  // one that runs beside others and has groups then for the first time; then none, read by the processor
        vc::ComputeBatch::count_prices(way);
        vc::ComputeBatch b;
        std::memset(data.map, 0, 4096);
        for (int k = 0; k < 3; ++k) of(0, 0), add(b, kLarge, 1, 1, true), add(b, kBeside, 2, 1, true), go(b);
        const auto quiet = b.counts_for(kLarge, pipe->cs_bytes);
        of(0, 1266), add(b, kLarge, 1, 1, true), add(b, kBeside, 2, 1, true), go(b);
        const auto then = b.counts_for(kLarge, pipe->cs_bytes);
        const bool as_was = std::abs(then.ms - 1266 * vc::unknown_group_ms(pipe->cs_bytes)) < 1;
        check(ok && quiet.chip && word(1) == 1266 && word(2) == 1266 && (way ? then.chip && then.ms > 0 && then.ms < 150 : !then.chip && as_was),
              std::format("prices of counts: {} a large program that had 1,266 groups in a set is expected to take {:.1f} ms{} {}", way ? "now" : "before (GDK_COUNT_PRICES=0)", then.ms, then.chip ? ", the chip reads its counts" : "", err.substr(0, 200)));
        if (way) {
          of(0, 40000), add(b, kLarge, 1, 1, true), go(b);  // 32 times as many: the time of its set allows them, and none is left out
          check(ok && word(1) == 41266, std::format("prices of counts: 40,000 groups after 1,266 in a set run all ({})", word(1)));
          continue;
        }
        for (int k = 0; k < 64; ++k) b.groups_read(kLarge, 0);
        check(!b.counts_for(kLarge, pipe->cs_bytes).chip, "prices of counts: before, the processor read them for ever");
      }
      vc::ComputeBatch::count_prices(1);
      {  // never seen: the processor looks first. Then by the dearest of many programs, not of a few. A heavy one with a time stays the processor's, one that had many groups once does not
        vc::ComputeBatch b;
        const uint32_t size = pipe->cs_bytes;
        b.dearest(0.05, 500);
        const bool unseen = !b.counts_for(kFresh, size).chip;
        b.groups_read(kFresh, 1000);
        const auto dear = b.counts_for(kFresh, size);
        vc::ComputeBatch f;
        f.dearest(0.05, 8), f.groups_read(kFresh, 1000);
        const bool few = !f.counts_for(kFresh, size).chip;
        check(unseen && few && dear.chip && std::abs(dear.ms - 100) < 0.01, std::format("prices of counts: of one never seen the processor reads them first, then the dearest of many programs is its price ({:.1f} ms), not of a few", dear.ms));
        vc::ComputeBatch none;
        none.groups_read(kFresh, 0);
        check(none.counts_for(kFresh, size).chip, "prices of counts: with nothing to go by, one read by the processor is enough when there were none");
        none.expect(kHeavy, 300, 1000), none.expect(kMany, 3.5, 2), none.groups_read(kMany, 640);
        const bool many = !none.counts_for(kMany, 1000).chip;
        uint32_t heavy = 0, reads = 0;
        for (int k = 0; k < 64; ++k) heavy += none.counts_for(kHeavy, 1000).chip, none.groups_read(kHeavy, 0);
        for (; reads < 64 && !none.counts_for(kMany, 1000).chip; ++reads) none.groups_read(kMany, 0);
        check(!heavy, std::format("prices of counts: a program that takes 300 ms stays the processor's however often it has no groups ({} of 64 went to the chip)", heavy));
        check(many && reads && reads < 8, std::format("prices of counts: 3.5 ms for 2 groups and 640 of them once (exec402's pso 52997): the chip's again after {} reads without groups", reads));
      }
      {  // more groups than a program without a time may have: left out, then the processor's, and the chip's again once it has a time
        vc::ComputeBatch b;
        std::memset(data.map, 0, 4096);
        b.dearest(0.0001, 500), b.groups_read(kMany, 1000);
        const bool first = b.counts_for(kMany, pipe->cs_bytes).chip;
        of(1, 40000), add(b, kMany, 5, 1, true, 1), go(b);
        const uint32_t left = word(5);
        const bool held = !b.counts_for(kMany, pipe->cs_bytes).chip;
        add(b, kMany, 5, 40000, false), go(b);
        const uint32_t ran = word(5);
        const auto again = b.counts_for(kMany, pipe->cs_bytes);
        add(b, kMany, 5, 1, true, 1), go(b);
        check(ok && first && !left && held && ran == 40000 && again.chip && word(5) == 80000,
              std::format("prices of counts: 40,000 groups of a large program without a time: {} ran, then the processor reads them ({}), {} ran, then the chip again ({:.1f} ms): {}", left, held, ran, again.ms, word(5)));
      }
      vc::ComputeBatch::count_prices(-1);
      for (const bool recorder : {false, true}) {  // sets of the old form are taken by the thread that decides, those of counts by the one that records: many of both in one batch, batch after batch
        vkhost::recorder::force(recorder);
        vc::ComputeBatch b;
        std::memset(data.map, 0, 4096), of(2, 3);
        const vc::Buffer* const bound[1] = {&data};
        const uint64_t before = vkhost::recorder::totals().waits;
        uint32_t want = 0, most = 0;
        for (uint32_t round = 0; round < 24; ++round) {
          for (uint32_t k = 0; k < 30; ++k) ok = b.add(*old_form, bound, 1, 1, 1, {}, &err, 5) && ok, add(b, kFresh, 7, 1, true, 2), ++want;
          ok = b.submit(&err) && ok;
          most = std::max(most, uint32_t(vkhost::recorder::totals().waits - before));
        }
        ok = b.wait(&err) >= 0 && ok;
        check(ok && word(50) == want && word(7) == 3 * want, std::format("sets apart: {} dispatches in the old form and as many counted ones, {} the recording thread: {} and {} ran {}", want, recorder ? "with" : "without", word(50), word(7), err.substr(0, 200)));
        static const bool apart = [] { const char* v = GDK_ENV("GDK_SETS_APART"); return !(v && *v == '0'); }();
        if (recorder) check(apart ? most < want / 2 : most >= want / 2, std::format("sets apart: how often somebody waited until everything before was recorded: {} times for {} of them (GDK_SETS_APART={})", most, want, int(apart)));
      }
      vkhost::recorder::force(-1);
    }
    if (auto* const title = static_cast<uint8_t*>(xmem::gpu_alloc(4u << 20, false))) {  // a read that passed the tree builder: compared when that is over, and nobody waits
      const bool held = g.owns_lock();
      if (held) g.unlock();
      const uint64_t at = reinterpret_cast<uint64_t>(title);
      std::string why;
      std::array<uint32_t, 64> held_words{};
      for (uint32_t k = 0; k < 64; ++k) held_words[k] = k * 0x9E3779B9u;
      bool ran = false, kept = false, waited = true, same = false, other = false, strict = false;
      passed_reads::g_forced = 1, passed_reads::g_kept.clear(), passed_reads::g_strict_left = 0;
      for (uint32_t groups = 32768; groups <= 131072 && !ran; groups *= 2) {
        std::memcpy(title + 0x180000, held_words.data(), sizeof held_words);
        replay::flush_compute();
        if (!replay::send_for_test(title, 1u << 20, true, groups, why)) break;
        const uint64_t looked = passed_reads::g_looked, others = passed_reads::g_other;
        kept = passed_reads::keep(held_words.data(), at + 0x180000, sizeof held_words);
        settle_passed();
        waited = !replay::sent_runs(), ran = !waited;
        if (!ran) { passed_reads::g_kept.clear(); continue; }
        const bool early = passed_reads::g_looked != looked;
        replay::flush_compute(), settle_passed();
        same = !early && passed_reads::g_looked == looked + 1 && passed_reads::g_other == others && passed_reads::g_kept.empty();
        kept = passed_reads::keep(held_words.data(), at + 0x180000, sizeof held_words) && kept;
        title[0x180010] ^= 1;
        replay::flush_compute(), settle_passed();
        other = passed_reads::g_other == others + 1;
        strict = !passed_reads::keep(held_words.data(), at + 0x180000, sizeof held_words) && passed_reads::g_strict_left == passed_reads::kStrict;
        passed_reads::g_other = others;
      }
      replay::flush_compute();
      passed_reads::g_forced = -1, passed_reads::g_kept.clear(), passed_reads::g_strict_left = 0;
      xmem::gpu_free(title);
      if (held) g.lock();
      check(ran && kept, "reads looked at later: the test runs " + why);
      check(!ran || same, "reads looked at later: not before the tree builder is over, then once, and they are the same");
      check(!ran || (other && strict), "reads looked at later: other bytes are noticed, and the next checks wait");
    }
    {  // markers: by the queue's timeline or with a fence each, behind every one of many short batches, some of them held back. What a marker says is over is over, and the processor sees what it wrote
      struct Way { double ms = 0; uint64_t sent = 0; uint32_t ahead = 0, stale = 0, n = 0; bool ok = false; };
      std::array<Way, 2> ways{};
      std::string why;
      std::unique_ptr<vc::Pipeline> fill;
      try {  // 64 KiB of one value, and some time
        const auto spv = gfx::ShaderCompiler::spirv().compile("struct P { uint at, value, loops, b; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer o;\n[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
                                                              "  uint x = id.x; for (uint k = 0; k < p.loops; ++k) x = x * 1664525u + 1013904223u; o.Store(p.at + id.x * 4, p.value + (x == 0x12345678u ? 1u : 0u) * 0u); }\n", L"main", L"cs_6_6");
        fill = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &why);
      } catch (const std::exception& e) {
        why = e.what();
      }
      constexpr uint32_t kRound = 1920, kPlaces = 128, kPart = 65536, kBurst = 48;
      vc::Buffer room = vc::make_buffer(kPlaces * kPart, false, true);
      vkhost::recorder::force(true);
      const bool line = vkhost::fault::progress() != nullptr;
      for (const int way : {0, 1, 0, 1}) {
        if (!fill || !line) break;
        vc::marker_values(way);
        std::memset(room.map, 0xFF, kPlaces * kPart);
        vkhost::fault::markers_alone = 0, vkhost::fault::markers_rode = 0, vkhost::fault::markers_sent = 0;
        vc::ComputeBatch b;
        b.set_depth(vc::ComputeBatch::deep());
        struct Mark { VkFence fence; uint64_t* value; uint64_t item, ticket; };
        std::deque<Mark> marks;
        Way& w = ways[way];
        w.ok = true;
        const uint64_t before = vkhost::fault::join_stats().sent;
        uint32_t seen = 0;
        const auto look = [&] {  // the oldest marker is waited for as the completion worker does
          const Mark m = marks.front();
          marks.pop_front();
          vkhost::recorder::reach(m.item, vkhost::recorder::Why::marker, 0);
          w.ok = (m.value ? vkhost::fault::wait_progress(*m.value) : vkhost::fault::wait_fences(vkhost::device(), 1, &m.fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS) && w.ok;
          const auto* const at = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(room.map) + (seen % kPlaces) * kPart);
          uint32_t old = 0;
          for (uint32_t k = 0; k < kPart / 4; k += 16) old += at[k] == ~0u || at[k] < seen;  // (a later one may have been there, too)
          w.stale += old != 0, w.ahead += !b.ticket_done(m.ticket), ++w.n, ++seen;  // (ahead: of the batch's own fence. Of batches that go together all fences but the last are sent behind the work)
          m.value ? vc::recycle_marker(m.value) : vc::recycle_marker(m.fence);
        };
        const auto t0 = std::chrono::steady_clock::now();
        for (uint32_t k = 0; k < kRound && w.ok; ++k) {
          const vc::Direct bound{0, vc::BindingType::storage_buffer, {room.buffer, room.offset, kPlaces * kPart}};
          const uint32_t push[4] = {(k % kPlaces) * kPart, k, 400, 0};
          b.title_dispatch(true);
          w.ok = b.add_direct(*fill, {&bound, 1}, {reinterpret_cast<const uint8_t*>(push), 16}, kPart / 256, 1, 1, &why) && b.submit(&why);
          Mark m{};
          m.ticket = b.last_ticket(), m.value = vc::marker_by_value(m.item);
          if (!m.value) m.fence = vc::submit_marker(&why, &m.item);
          w.ok = w.ok && (m.value || m.fence) && (way == 1) == (m.value != nullptr);
          marks.push_back(m);
          if (marks.size() >= 2 * kBurst) while (marks.size() > kBurst) look();  // (many at once, as the replaying thread gives them)
        }
        while (!marks.empty()) look();
        w.ok = b.wait(&why) >= 0 && w.ok;
        w.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), w.sent += vkhost::fault::join_stats().sent - before;
        if (way == 1) check(vkhost::fault::markers_alone + vkhost::fault::markers_rode + vkhost::fault::markers_sent == kRound, "markers by value: each is counted once");
      }
      vc::marker_values(-1), vkhost::recorder::force(-1);
      check(fill != nullptr, "markers: the program of the test " + why.substr(0, 200));
      if (!line) std::printf("  markers by value: not tested, there is no timeline (GDK_START_EARLY_MS=0)\n");
      for (int way = 0; way < 2 && fill && line; ++way)
        check(ways[way].ok && ways[way].n == 2 * kRound && !ways[way].stale && (way || !ways[way].ahead),
              std::format("markers {}: {} looked at, {} came before the processor saw what their batch wrote, {} before the batch's own fence {}", way ? "by value" : "with a fence", ways[way].n, ways[way].stale, ways[way].ahead, why.substr(0, 200)));
      if (fill && line) std::printf("  markers behind %u short batches: with a fence each %.1f ms and %llu submissions, by value %.1f ms and %llu\n", kRound, ways[0].ms / 2, (unsigned long long)ways[0].sent / 2, ways[1].ms / 2,
                                    (unsigned long long)ways[1].sent / 2);
    }
    {  // a Signal with work on the queue that is none of the lists': it does not stand here until that is over, and its value does not come before
      const bool held = g.owns_lock();
      if (held) g.unlock();
      std::string why;
      std::unique_ptr<vc::Pipeline> spin;
      try {
        const auto spv = gfx::ShaderCompiler::spirv().compile("struct P { uint loops, a, b, c; }; [[vk::push_constant]] P p; [[vk::binding(0)]] RWByteAddressBuffer o;\n[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
                                                              "  uint x = id.x; for (uint k = 0; k < p.loops; ++k) x = x * 1664525u + 1013904223u; if (x == 0x12345678u) o.Store((id.x & 15) * 4, x); }\n", L"main", L"cs_6_6");
        spin = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", {{0, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &why);
      } catch (const std::exception& e) {
        why = e.what();
      }
      vc::Buffer room = vc::make_buffer(256);
      const auto settled = [] {  // the completion worker has nothing left
        for (int k = 0; k < 400; ++k, Sleep(5)) if (std::lock_guard l(g_gpu_lock); g_gpu_work.empty()) return;
      };
      bool ran = false, early = false, came = false, old_waits = false, at_once = false;
      for (uint32_t groups = 8192; spin && groups <= 131072 && !ran; groups *= 2) {
        replay::flush_compute(), flush_fast_batch_async_if_pending();
        settled();
        vc::ComputeBatch b;
        const vc::Direct bound{0, vc::BindingType::storage_buffer, {room.buffer, room.offset, 256}};
        const uint32_t push[4] = {20000, 0, 0, 0};
        const auto send = [&] { return b.add_direct(*spin, {&bound, 1}, {reinterpret_cast<const uint8_t*>(push), 16}, groups, 1, 1, &why) && b.submit(&why); };
        const auto runs = [&] { return !b.ticket_done(b.last_ticket()); };
        ConsoleQueue queue{};
        static ConsoleFence fence{};  // (the completion worker may still hold it for a moment)
        fence.header.vtbl = g_fence_table.data(), fence.header.refs = 1;
        if (!fence.timeline) fence.timeline = vkhost::create_timeline(0);
        const uint64_t base = f_completed(&fence);
        g_signal_markers_forced = 1;
        if (!send()) break;
        const HRESULT hr = signal_now(&queue, &fence, base + 1);
        const bool still = runs();
        early = still && f_completed(&fence) > base && runs();
        ran = SUCCEEDED(hr) && still;
        b.wait(&why);
        for (int k = 0; k < 400 && f_completed(&fence) < base + 1; ++k) Sleep(5);
        came = f_completed(&fence) == base + 1;
        settled();
        g_signal_markers_forced = 0;
        if (!send()) break;
        old_waits = SUCCEEDED(signal_now(&queue, &fence, base + 2)) && !runs() && f_completed(&fence) == base + 2;
        b.wait(&why);
        g_signal_markers_forced = 1, settled();
        const uint64_t once = g_signals_at_once;
        for (int k = 0; k < 200 && !vkhost::fault::queue_idle(); ++k) Sleep(1);
        at_once = !vkhost::fault::progress() || (SUCCEEDED(signal_now(&queue, &fence, base + 3)) && f_completed(&fence) == base + 3 && g_signals_at_once == once + 1);
      }
      g_signal_markers_forced = -1;
      if (held) g.lock();
      check(ran, "a Signal behind somebody else's work: the thread goes on while that runs " + why.substr(0, 200));
      check(!ran || (!early && came), "a Signal behind somebody else's work: its value comes when that is over, not before");
      check(!ran || old_waits, "a Signal behind somebody else's work: GDK_SIGNAL_MARKERS=0 waits as before");
      check(!ran || at_once, "a Signal with nothing on the queue is there at once");
    }
  }
