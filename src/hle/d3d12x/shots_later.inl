// shots_later.inl (2026-12-27), part of d3d12x.cpp: the pictures for the comparison (GDK_BURST_AT, GDK_SHOTS) without a stop. Each of them waited until the chip had done all it had been given, up to a
// third of a picture's work, read the image back, halved it and wrote the file, and then the chip had nothing to do: 16 ms a picture over the whole of exec379's film, cafe and cell (one every
// three seconds and four at each of the 40 places); when the player plays there is one every five seconds. Now a copy of the image goes to the queue where the wait began, and a thread of its own waits for that copy, halves it and writes the
// file. The queue runs in order, so the copy shows the same picture. An image is only let go by work that is given to the queue later, or behind shots_over(). GDK_SHOTS_LATER=0: with a stop, as before.
bool save_half_picture(const uint8_t* px, uint32_t w, uint32_t h, const std::filesystem::path& to) {  // four bytes a texel; every second one of every second row
  const uint32_t hw = w / 2, hh = h / 2;
  std::vector<uint8_t> half;
  try {
    half.resize(size_t(hw) * hh * 3);
  } catch (const std::bad_alloc&) {  // (a diagnostic picture is no reason to end the game)
    return false;
  }
  for (uint32_t y = 0; y < hh; ++y)
    for (uint32_t x = 0; x < hw; ++x)
      for (int c = 0; c < 3; ++c) half[(size_t(y) * hw + x) * 3 + c] = px[(size_t(2 * y) * w + 2 * x) * 4 + c];
  auto part = to;
  part += L".part";  // (whoever looks for the file finds it whole)
  FILE* const f = _wfopen(part.c_str(), L"wb");
  if (!f) return false;
  bool ok = std::fprintf(f, "P6\n%u %u\n255\n", hw, hh) > 0;
  ok = std::fwrite(half.data(), 1, half.size(), f) == half.size() && ok, ok = std::fclose(f) == 0 && ok;
  std::error_code ec;
  if (ok) std::filesystem::rename(part, to, ec);
  if (!ok || ec) std::filesystem::remove(part, ec), ok = false;
  return ok;
}
struct ShotsLater {  // (g_compose_lock)
  struct One {
    vkhost::compute::Readback read;
    uint32_t w = 0, h = 0;
    std::filesystem::path to;
    std::chrono::steady_clock::time_point asked;
    double ms = 0;             // until the file was there
    bool saved = false;
    std::atomic<bool> copied{false}, over{false};  // the image is no longer needed; the thread is done with this
  };
  static constexpr size_t kMost = 6;  // 8 MiB each
  std::vector<std::unique_ptr<One>> open;
  uint32_t taken = 0, stops = 0, failed = 0;
  double give_ms = 0, stop_ms = 0, late_ms = 0, longest = 0;
  std::chrono::steady_clock::time_point told = std::chrono::steady_clock::now();
  static bool on() {
    static const bool v = [] { const char* e = GDK_ENV("GDK_SHOTS_LATER"); return !(e && *e == '0'); }();
    return v;
  }
  bool take(const vkhost::compute::Image& img, const std::string& file) {  // false: the caller takes it with a stop
    if (!on() || open.size() >= kMost || !img.image || img.depth_aspect || img.bytes() != size_t(img.width) * img.height * 4) return false;
    const auto t0 = std::chrono::steady_clock::now();
    auto one = std::make_unique<One>();
    one->w = img.width, one->h = img.height, one->asked = t0;
    const char* dir = GDK_ENV("GDK_CAPTURE_DIR");
    one->to = std::filesystem::path(dir && *dir ? dir : ".") / file;
    if (!one->read.start(img)) return false;
    One* const o = one.get();
    try {
      std::thread([o] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        o->read.done(true);
        o->copied.store(true, std::memory_order_release);
        if (o->read.ok()) o->saved = save_half_picture(o->read.bytes().data(), o->w, o->h, o->to);
        o->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - o->asked).count();
        o->over.store(true, std::memory_order_release);
      }).detach();
    } catch (const std::system_error&) {  // no thread to be had
      return false;                       // (the copy is waited for as `one` goes)
    }
    open.push_back(std::move(one));
    ++taken, give_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return true;
  }
  void sweep() {  // once a picture
    std::erase_if(open, [&](const std::unique_ptr<One>& o) {
      if (!o->over.load(std::memory_order_acquire)) return false;
      late_ms += o->ms, longest = std::max(longest, o->ms);
      if (!o->saved && ++failed <= 4) log::warn("d3d12x: the picture {} could not be saved", o->to.string());
      return true;
    });
    const auto now = std::chrono::steady_clock::now();
    if (now - told < std::chrono::seconds(10)) return;
    if (taken || stops)
      log::info("d3d12x: pictures for the comparison, last {:.0f} s: {} without a stop ({:.1f} ms of this thread, {} still on their way, the files {:.0f} ms later in all, the last at most {:.0f}), {} with one "
                "({:.0f} ms)", std::chrono::duration<double>(now - told).count(), taken, give_ms, open.size(), late_ms, longest, stops, stop_ms);
    taken = stops = 0, give_ms = stop_ms = late_ms = longest = 0, told = now;
  }
  void copies_done() {  // the images may go
    for (const auto& o : open) while (!o->copied.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  struct Stop {  // one with a stop, for the log
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~Stop();
  };
};
ShotsLater& g_shots_later = *new ShotsLater;  // (never destroyed: at the end of the process its threads are gone)
ShotsLater::Stop::~Stop() { ++g_shots_later.stops, g_shots_later.stop_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
void shots_over() { g_shots_later.copies_done(); }
