  // values_test.inl: the parts F (read_title_u64), G (linear textures that change at every look) and I (names of notes) of agent62's patch; behind thread_relief_test.inl's last block in selftest_park.
  {  // F: a value a queue waits for: the same as by way of the system, wherever the address points
    const auto system = [](uint64_t at, uint64_t& v) {
      SIZE_T got = 0;
      v = 0;
      return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(uintptr_t(at)), &v, sizeof v, &got) != FALSE && got == sizeof v;
    };
    const char* const e = GDK_ENV("GDK_QUICK_VALUES");
    const bool quick = !(e && *e == '0');
    uint8_t* p = nullptr;  // three pages below 2^40: there, there for nobody, only reserved
    for (uint64_t at = 1ull << 38; !p && at < 1ull << 39; at += 1ull << 30) p = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(at), 3 * 4096, MEM_RESERVE, PAGE_NOACCESS));
    const uint64_t at = uint64_t(uintptr_t(p));
    DWORD old = 0;
    const bool laid = p && VirtualAlloc(p, 8192, MEM_COMMIT, PAGE_READWRITE) && VirtualProtect(p + 4096, 4096, PAGE_NOACCESS, &old);
    bool same = laid;
    uint64_t v = 0, w = 0, before = g_quick_values;
    for (const uint64_t x : {0ull, 1ull, ~0ull, 0x8000000000000001ull, 7ull}) same = same && write_title_u64(at + 4088, x) && read_title_u64(at + 4088, v) && system(at + 4088, w) && v == x && w == x;
    check(same, "values queues wait for: what was written last, at every look");
    check(g_quick_values - before == (quick ? 5 : 0), std::format("... without asking the system: {} of 5", g_quick_values - before));
    bool none = laid;
    before = g_quick_values;
    for (const uint64_t x : {at + 4096, at + 8192, at + 4, at + 4084, 0ull, 8ull, 0xFFF8ull, 1ull << 40, (1ull << 40) - 4, ~7ull}) v = 77, none = none && !read_title_u64(x, v) && !v;
    check(none && g_quick_values == before, "... where nothing can be read, or not eight whole bytes: no value, and 0");
    if (p) VirtualFree(p, 0, MEM_RELEASE);
    const bool lazy_was = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);  // as in the game: the chip gets a piece when a program names it, not the whole block at once
    if (auto* const q = static_cast<uint8_t*>(xmem::gpu_alloc(64ull << 20, false))) {  // a block whose pages come with the first use
      const uint64_t far_in = uint64_t(uintptr_t(q)) + (40ull << 20) + 256;
      const bool late = xmem::commits_on_use(far_in);
      const bool away = !late || xmem::untouched(far_in, far_in + 1) != far_in;
      SetLastError(1234);
      v = 77;
      const bool read = read_title_u64(far_in, v);
      const DWORD error = GetLastError();
      const bool there = xmem::untouched(far_in, far_in + 1) == far_in;
      check(away && read && !v && error == 1234 && there && write_title_u64(far_in, 5) && read_title_u64(far_in, v) && v == 5,
            std::format("... in a page nobody has used: 0, then it is there (late {}, away {}, read {}, there {}, error {})", late, away, read, there, error));
      xmem::gpu_free(q);
    }
    vkhost::gpuva::set_lazy(lazy_was);
  }
  if (title_textures_enabled()) {  // G: a linear texture that is another one at every look, then stays, then changes once more: the chip has what the title's memory has, at every look
    constexpr uint32_t kW = 256, kH = 64;
    const bool on = needless::restless_textures() && !GDK_ENV("GDK_TITLE_TEXTURE_EXACT") && !GDK_ENV("GDK_TITLE_TEXTURE_HASH") && !GDK_ENV("GDK_TITLE_TEXTURE_TRANSIENT");
    for (const bool batched : {false, true}) {
      auto* const p = static_cast<uint8_t*>(xmem::gpu_alloc(kW * kH, false));
      const uint64_t base = uint64_t(uintptr_t(p));
      const std::array<uint32_t, 8> t{uint32_t(base >> 8), uint32_t(base >> 40) & 0xFF | 1u << 20 | (kW - 1) << 30, (kW - 1) >> 2 | (kH - 1) << 14, 4u | 9u << 28, 0, 0, 0, 0};  // IMG_FMT_8_UNORM, 2D, SW_MODE 0
      const uint64_t sent = g_title_texture_uploads, unhashed = needless::g_tally.unhashed;
      uint32_t wrong = 0, first_wrong = ~0u;
      uint64_t still = 0;  // sent while nothing changed any more
      std::string why, e;
      std::vector<uint8_t> back(kW * kH);
      for (uint32_t look = 0; p && look < 40; ++look) {
        const uint32_t what = look == 8 ? 3 : look < 12 ? look : look < 31 ? 11 : 31;  // (8: again what the last look with a comparison saw; the chip has 7's)
        for (uint32_t k = 0; k < kW * kH; ++k) p[k] = what == 5 ? 0 : uint8_t((k * 2654435761u >> 13) + what * 37);  // (5: all zeros)
        if (const auto it = g_title_textures.find({base, kW, kH, 1u}); it != g_title_textures.end()) it->second.checked_present = ~0ull;  // the next picture
        const uint64_t had = g_title_texture_uploads;
        const vc::Image* const im = title_texture_locked(t, why, nullptr, batched);
        if (look >= 18 && look != 31) still += g_title_texture_uploads - had;
        if (batched) flush_fast_batch_locked();
        if (!im || im->width != kW || im->height != kH || !vc::download(*im, back, &e) || std::memcmp(back.data(), p, back.size())) ++wrong, first_wrong = std::min(first_wrong, look);
      }
      const std::string name = batched ? "a linear texture that changes at every look, sent with the draws: " : "a linear texture that changes at every look: ";
      check(p && !wrong, name + std::format("the chip has the title's bytes ({} of 40 looks wrong, first {}; {}{})", wrong, first_wrong, why, e));
      const uint64_t n_sent = g_title_texture_uploads - sent, n_unhashed = needless::g_tally.unhashed - unhashed;
      check(n_unhashed == (on ? 10 : 0) && n_sent == (on ? 18 : 13), name + std::format("{} sent, {} of them without a comparison", n_sent, n_unhashed));
      check(!still, name + std::format("when it stays, it is soon left alone ({} sent)", still));
      for (auto it = g_title_textures.begin(); it != g_title_textures.end();)
        if (std::get<0>(it->first) == base) { if (it->second.image.image) retire_title_image(std::move(it->second.image)); it = g_title_textures.erase(it); }
        else ++it;
      flush_fast_batch_locked();
      if (p) xmem::gpu_free(p);
    }
  }
  {  // I: the names of indirect calls in the log
    bool right = true;
    for (const uint32_t type : {0u, 1u, 2u, 10u, 105u, 7u}) {
      const char* const full = indirect_name(type, false);
      const char* const empty = indirect_name(type, true);
      right = right && std::string(full) + " empty" == empty && in_this_module(full) && in_this_module(empty);
    }
    check(right && !std::strcmp(indirect_name(10, false), "DISPATCH_MESH"), "indirect calls: the empty ones have the same name with ' empty' behind it, and none is put together");
  }
  needless::tell(10), programs::tell(10);  // (the lines a run writes every ten seconds, once)
