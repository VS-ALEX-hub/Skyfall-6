  {  // args_once_test.inl (2026-12-29), a part of selftest_park: whether the chip still writes the numbers of a call is asked once (GDK_ARGS_ONCE), and the clock of the replay profile
    if (auto* const title = static_cast<uint8_t*>(xmem::gpu_alloc(65536, false))) {
      xmem::commit_used(uint64_t(uintptr_t(title)), 65536);
      const uint64_t at = uint64_t(uintptr_t(title));
      g.unlock();
      std::string why;
      bool before = false, during = true, beside = false, after = false, asked = false, still = false, sent = false;
      replay::flush_compute();
      const bool none = replay::gpu_still_writes(at + 0x8000, 16, &before);
      for (uint32_t groups = 20000; groups <= 320000 && !asked; groups *= 2) {
        sent = replay::send_for_test(title + 0x8000, 64, false, groups, why);
        if (!sent) break;
        still = replay::gpu_still_writes(at + 0x8000, 16, &during), replay::gpu_still_writes(at + 0x4000, 16, &beside);
        asked = replay::sent_runs();  // (else it was over before the questions)
        replay::flush_compute();
      }
      const bool later = replay::gpu_still_writes(at + 0x8000, 16, &after);
      g.lock();
      check(sent && asked, "numbers read once: a dispatch that is still running: " + why);
      check(!none && before && !during && beside && !later && after,
            std::format("numbers read once: before {}, while a dispatch writes there {} (and the chip can read them: {}), beside it {}, behind it {}", before, during, still, beside, after));
      xmem::gpu_free(title);
    } else check(false, "numbers read once: no memory");
    double theirs = 0, ours = 0;
    bool alike = false;
    for (int k = 0; k < 5 && !alike; ++k) {  // (this thread may be put aside between the two clocks: then once more. A wrong rate is wrong every time)
      const auto a = std::chrono::steady_clock::now();
      const auto b = ProfClock::now();
      Sleep(50);
      const auto d = ProfClock::now();
      const auto c = std::chrono::steady_clock::now();
      theirs = std::chrono::duration<double, std::milli>(c - a).count(), ours = std::chrono::duration<double, std::milli>(d - b).count();
      alike = ours > 45 && ours <= theirs * 1.005 && ours >= theirs * 0.99;
    }
    check(alike, std::format("the profile's clock: {:.3f} ms by Windows, {:.3f} by the processor's counter", theirs, ours));
    uint64_t ticks[2] = {}, sum = 0;
    for (int k = 0; k < 2; ++k) {
      const uint64_t from = __rdtsc();
      for (int n = 0; n < 20000; ++n) sum += uint64_t((k ? ProfClock::now() : std::chrono::steady_clock::now()).time_since_epoch().count());
      ticks[k] = __rdtsc() - from;
    }
    std::printf("  a look at the clock: %.0f ticks by Windows, %.0f by the processor's counter%s\n", double(ticks[0]) / 20000, double(ticks[1]) / 20000, sum ? "" : ".");
    {  // GDK_PIECES_BY_CHANGE (memory_windows.inl): a piece all programs share that was taken from the chip and is the title's again is shown at the next look, not only when all are gone over (twice a second)
      namespace gva = vkhost::gpuva;
      const bool lazy_was = gva::lazy();
      gva::set_lazy(true);  // (as in the game)
      constexpr uint64_t kSize = 8ull << 20;
      if (auto* const block = static_cast<uint8_t*>(xmem::gpu_alloc(kSize, false))) {
        std::memset(block, 1, kSize);
        const uint32_t from = uint32_t((uint64_t(uintptr_t(block)) + (2u << 20) - 1) >> 21);
        const auto place = [&](uint32_t k) { return reinterpret_cast<const void*>(uint64_t(from + k) << 21); };
        for (uint32_t k = 0; k < 3; ++k) lean_share(from + k);
        LeanOpen program;
        program.shares = true;
        LeanMemoryTable table;
        std::vector<uint32_t> regions;
        const auto look = [&] { Sleep(110), lean_windows(program, table, regions); };
        look();
        uint32_t lost = 0, stayed = 0;
        const bool all = gva::mirrored(place(0), 2u << 20) && gva::mirrored(place(1), 2u << 20) && gva::mirrored(place(2), 2u << 20);
        for (uint32_t n = 0; n < 12; ++n) {
          gva::unmirror(place(n % 3), 2u << 20), gva::mirror(place(n % 3), 2u << 20);
          stayed += gva::mirrored(place(n % 3), 2u << 20);
          look();
          for (uint32_t k = 0; k < 3; ++k) lost += !gva::mirrored(place(k), 2u << 20);
        }
        check(all && !stayed && !lost, std::format("shared pieces: 3 pieces, one of them taken away and given back 12 times: shown at first {}, still shown when taken {} times, not shown at the next look {} times", all, stayed, lost));
        xmem::gpu_free(block);
      } else check(false, "shared pieces: no memory");
      gva::set_lazy(lazy_was);
    }
  }
