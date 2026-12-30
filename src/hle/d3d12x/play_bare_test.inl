  {  // play_bare_test.inl (2026-12-30), a part of selftest_park: whole effects off while one plays (GDK_PLAY_BARE)
    const std::string wrong = replay::play_bare_check();
    check(wrong.empty(), "low graphics, whole effects off:" + wrong);
    g.unlock();
    const std::string chip = replay::play_bare_chip_check(0x7b40000000);
    g.lock();
    check(chip.empty(), "low graphics, whole effects off, what stands in their place:" + chip);
    for (uint64_t k = 0; k < 6; ++k)
      if (const auto it = g_compose.find(0x7b40000000 + k * 0x1000000); it != g_compose.end()) g_compose.erase(it);
  }
