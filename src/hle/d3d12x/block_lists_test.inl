  // block_lists_test.inl (2026-12-27), a part of selftest_park: this module's operator new and delete, whose blocks of up to 64 KiB each thread keeps on lists of its own (loader/small_blocks.inl).
  {
    std::atomic<uint64_t> wrong{0}, made{0};
    std::mutex lock;
    std::vector<std::pair<uint8_t*, size_t>> handed;  // made by one thread, freed by another
    const auto mark = [](uint8_t* p, size_t size) { p[0] = uint8_t(size), p[size - 1] = uint8_t(size >> 8), p[size / 2] = uint8_t(size ^ uintptr_t(p) >> 4); };
    const auto right = [](const uint8_t* p, size_t size) { return size < 3 || (p[size / 2] == uint8_t(size ^ uintptr_t(p) >> 4) && p[0] == uint8_t(size) && p[size - 1] == uint8_t(size >> 8)); };
    {
      std::vector<std::jthread> team;
      for (uint32_t t = 0; t < 4; ++t)
        team.emplace_back([&, t] {
          uint64_t r = 0x9E3779B97F4A7C15ull * (t + 1);
          const auto some = [&] { return r ^= r << 13, r ^= r >> 7, r ^= r << 17, uint32_t(r >> 32); };
          std::vector<std::pair<uint8_t*, size_t>> own;
          for (uint32_t k = 0; k < 60000; ++k) {
            const size_t size = some() % 8 ? 3 + some() % (some() % 3 ? 9000 : 70000) : 3 + some() % 1000;
            auto* const p = static_cast<uint8_t*>(::operator new(size));
            if (uintptr_t(p) & 15) ++wrong;
            mark(p, size), own.push_back({p, size}), ++made;
            if (own.size() > 60) {
              const size_t at = some() % own.size();
              const auto [q, n] = own[at];
              own[at] = own.back(), own.pop_back();
              if (!right(q, n)) ++wrong;
              if (some() % 4) { ::operator delete(q); continue; }
              std::pair<uint8_t*, size_t> other{};
              {
                std::lock_guard l(lock);
                handed.push_back({q, n});
                if (handed.size() > 40) other = handed.front(), handed.erase(handed.begin());
              }
              if (other.first) { if (!right(other.first, other.second)) ++wrong; ::operator delete(other.first); }
            }
          }
          for (const auto& [q, n] : own) { if (!right(q, n)) ++wrong; ::operator delete(q); }
        });
    }
    for (const auto& [q, n] : handed) { if (!right(q, n)) ++wrong; ::operator delete(q); }
    check(!wrong && made == 240000, std::format("blocks: 240,000 of 3 bytes to 70 KB by four threads, {} are not as they were written", wrong.load()));
    for (const size_t size : {size_t(600), size_t(1500), size_t(8000), size_t(20000), size_t(60000), size_t(100000)}) {
      void* some[4];
      const auto t = std::chrono::steady_clock::now();
      for (int k = 0; k < 20000; ++k) {
        for (auto& p : some) p = ::operator new(size), *static_cast<volatile uint8_t*>(p) = 1;
        for (auto& p : some) ::operator delete(p);
      }
      std::printf("  blocks of %zu bytes: %.0f ns to get and give back\n", size, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t).count() / 80000);
    }
  }
