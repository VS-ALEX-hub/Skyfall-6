  {  // air_test.inl (2026-12-29), a part of selftest_park: the title's fog, clouds and maps of the sky not in every picture; the sun's shadow by rays
    const std::string wrong = replay::air_check();
    check(wrong.empty(), "low graphics, the air:" + wrong);
    g.unlock();
    const std::string fill = replay::air_fill_check(0x7b20000000);
    g.lock();
    check(fill.empty(), "low graphics, the sun's shadow by rays:" + fill);
    if (const auto it = g_compose.find(0x7b20000000); it != g_compose.end()) g_compose.erase(it);
  }
