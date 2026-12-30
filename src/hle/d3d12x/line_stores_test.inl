  // line_stores_test.inl (2026-12-26), a part of selftest_park: the processor's bytes beside a copy of 8 bytes (line_stores.inl, line_check.inl). The old way has to lose some: else the test shows nothing.
  {
    const bool was_lazy = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);
    auto* const lines = static_cast<uint8_t*>(xmem::gpu_alloc(65536, false));
    check(lines != nullptr, "lines: memory for them");
    if (lines) {
      g.unlock();
      const replay::LineCheck chip = replay::line_check(lines, false), ours = replay::line_check(lines, true);
      g.lock();
      check(chip.ran && ours.ran, "lines: the test runs: " + chip.why + ours.why);
      check(!chip.ran || chip.lost, std::format("lines: copies of 8 bytes by the chip take {} of {} counts beside them back", chip.lost, chip.counted));
      check(!ours.ran || (!ours.lost && !ours.early && !ours.wrong), std::format("lines: stored by the processor, {} of {} counts are lost; {} copies missing when the value behind them is seen, {} at the end", ours.lost, ours.counted, ours.early, ours.wrong));
      xmem::gpu_free(lines);
    }
    vkhost::gpuva::set_lazy(was_lazy);
  }
