  {  // effect_cuts_test.inl (2026-12-30), a part of selftest_park: effects cut in the low graphics setting (GDK_PLAY_CUTS)
    const std::string wrong = replay::effect_cuts_check();
    check(wrong.empty(), "low graphics, the cuts:" + wrong);
    g.unlock();
    const std::string fill = replay::effect_cuts_fill_check(0x7b30000000);
    g.lock();
    check(fill.empty(), "low graphics, what glass sees anew:" + fill);
    if (const auto it = g_compose.find(0x7b30000000); it != g_compose.end()) g_compose.erase(it);
  }
