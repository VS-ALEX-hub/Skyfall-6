  // trees_apart_test.inl (2026-12-27), a part of selftest_park: a read for a draw goes on while a pass of the tree builder may write there, and waits for everybody else (trees_apart.inl). First the old
  // way, where it has to wait: else the test shows nothing.
  if (auto* const title = static_cast<uint8_t*>(xmem::gpu_alloc(4u << 20, false))) {
    const uint64_t at = reinterpret_cast<uint64_t>(title);
    for (uint32_t k = 0; k < (4u << 20) / 4; ++k) reinterpret_cast<uint32_t*>(title)[k] = k * 0x9E3779B9u;
    const int was = replay::trees_apart_for_test(1);
    std::string why;
    bool ran = false, old_waits = false, right = true, free = false, looks = false, others = false, elsewhere = false, first_kind = false, over = false;
    std::array<uint32_t, 1024> got{};
    const auto read = [&](uint64_t from) {
      got.fill(0);
      right = copy_from_title(got.data(), reinterpret_cast<const void*>(from), sizeof got) && !std::memcmp(got.data(), reinterpret_cast<const void*>(from), sizeof got) && right;
    };
    g.unlock();
    for (uint32_t groups = 4096; groups <= 65536 && !ran; groups *= 4) {
      const auto send = [&](uint64_t from, uint64_t bytes, bool tree) { return replay::send_for_test(title + from, bytes, tree, groups, why) && replay::sent_runs(); };
      replay::flush_compute();
      {
        CopyKind drawing("mesh draw tables");
        replay::trees_apart_for_test(0);
        if (!send(0, 4u << 20, true)) continue;  // (over too early to tell)
        read(at + 0x10000), old_waits = !replay::sent_runs();
        replay::trees_apart_for_test(1);
        replay::flush_compute();
        if (!send(0, 4u << 20, true)) continue;
        looks = replay::compute_may_write(at + 0x20000, 4096) && !has_to_wait(at + 0x20000, 4096);
        read(at + 0x20000), read(at + 0x3FF000);
        if (!replay::sent_runs()) continue;
        free = true;
        if (!send(0x100000, 0x8000, false)) continue;  // somebody else, to 32 KiB of it
        elsewhere = !has_to_wait(at + 0x20000, 4096) && !has_to_wait(at + 0x110000, 4096);
        if (!replay::sent_runs()) continue;
        others = has_to_wait(at + 0x100000, 4096);
        read(at + 0x100000), others = others && !replay::sent_runs() && !has_to_wait(at + 0x100000, 4096);
        replay::flush_compute();
      }
      if (!send(0, 4u << 20, true)) continue;
      read(at + 0x30000), first_kind = !replay::sent_runs();  // not for a draw: it waits as ever
      replay::flush_compute();
      CopyKind drawing("draw tables");
      over = !has_to_wait(at, 4u << 20), ran = true;
    }
    replay::flush_compute();
    g.lock();
    replay::trees_apart_for_test(was);
    check(ran, "trees apart: the test runs: " + (why.empty() ? std::string("each batch was over too early, or a read waited for it") : why));
    check(!ran || old_waits, "trees apart: the old way waits for the tree builder");
    check(!ran || (free && looks), "trees apart: a read for a draw does not");
    check(!ran || others, "trees apart: it waits for another writer at that place");
    check(!ran || elsewhere, "trees apart: and not for what that one writes elsewhere in the same tree");
    check(!ran || first_kind, "trees apart: a read for something else waits for the tree builder");
    check(!ran || over, "trees apart: nothing to wait for when all is over");
    check(right, "trees apart: the bytes are those of the title's memory");
    xmem::gpu_free(title);
  }
