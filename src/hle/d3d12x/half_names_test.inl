  {  // half_names_test.inl (2026-12-27), a part of selftest_park: a program compiled without the chip's half multiply-adds is not taken for one with them, and nobody else's name changes
    const std::string wrong = replay::half_names_check();
    check(wrong.empty(), "names of compiled programs, half multiply-adds on and off:" + wrong);
  }
