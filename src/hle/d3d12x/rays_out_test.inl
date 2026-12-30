  {  // rays_out_test.inl (2026-12-27), a part of selftest_park: GDK_PLAY_NO_RAYS is off by itself and then no dispatch is looked at; its list; our light on the chip
    const std::string wrong = replay::rays_out_check();
    check(wrong.empty(), "GDK_PLAY_NO_RAYS:" + wrong);
    rays_out::Tops t;
    for (const uint64_t a : {5ull, 3ull, 9ull, 3ull}) t.note(a << 8);
    check(t.at == std::vector<uint64_t>{3 << 8, 5 << 8, 9 << 8} && t.has(5 << 8) && !t.has(6 << 8), "GDK_PLAY_NO_RAYS: the top trees");
  }
