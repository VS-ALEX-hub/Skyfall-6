  // send_first_test.inl (2026-12-27), a part of selftest_park: batches of draws one behind the other, each sent before those that are done are taken apart (flush_fast_batch_async_locked).
  if (async_submit_on()) {
    std::string e;
    vc::Image im = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 2u, 4, &e);
    check(im.image != VK_NULL_HANDLE, "send first: an image: " + e);
    const uint64_t sent = g_async_batches.load();
    size_t most = 0;
    uint32_t refused = 0;
    float colour[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (uint32_t k = 1; im.image && k <= 40; ++k) {
      if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
      colour[0] = float(k) / 255.0f, colour[1] = float(k * 5) / 255.0f;
      refused += !g_fast_batch->clear_image(im, colour, &e);
      flush_fast_batch_async_locked();
      most = std::max(most, g_inflights.size());
      if (k % 8 == 0) {  // the chip is done with all of them: at most this one and the next stay
        const uint64_t id = g_inflights.empty() ? 0 : g_inflights.back()->causal_id, since = GetTickCount64();
        while (g_gpu_completed_seen.load(std::memory_order_acquire) < id && GetTickCount64() - since < 5000) _mm_pause();
      }
    }
    check(!refused && g_async_batches.load() - sent == 40, std::format("send first: {} batches went out, {} refused: {}", g_async_batches.load() - sent, refused, e));
    check(most <= max_inflight_batches(), std::format("send first: at most {} on their way, {} may be", most, max_inflight_batches()));
    if (im.image) {
      if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
      refused = !g_fast_batch->clear_image(im, colour, &e);
      flush_fast_batch_async_locked();
      check(!refused && (max_inflight_batches() <= 2 || g_inflights.size() <= 2), std::format("send first: those that are done are taken apart behind it ({} left)", g_inflights.size()));
    }
    complete_inflight_locked();
    std::vector<uint8_t> px(im.image ? im.bytes() : 0);
    const bool read = im.image && vc::download(im, px, &e);
    check(read && g_inflights.empty() && px[0] == 40 && px[1] == 200 && px[px.size() - 4] == 40 && px[px.size() - 3] == 200, "send first: the last clear stands in the image: " + e);
  }
