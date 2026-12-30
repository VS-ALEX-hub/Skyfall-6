// (2026-12-24) GDK_SURFACE_DUMP=<from s>,<every s>,<times>:<hex address>[,<hex address>...]: the exact values of these surfaces at the end of a frame, some times
// in a run (diagnosis). A frame capture takes seconds (exec294: 30, and the title's own watchdog ended the run); this takes the download of what is named.
// Files: <GDK_CAPTURE_DIR>/dump/<time in ms>_0x<address>_<width>x<height>x<depth>_f<VkFormat>.bin, rows from the top, as the image holds them.
// The seconds count from the first present. Included by d3d12x.cpp (needs g_compose, g_depth; g_compose_lock is held).
struct SurfaceDump {
  double from = 0, every = 0;
  int times = 0;
  std::vector<uint64_t> of;
  SurfaceDump() {
    const char* e = GDK_ENV("GDK_SURFACE_DUMP");
    if (!e || !*e) return;
    const char* list = std::strchr(e, ':');
    if (!list || std::sscanf(e, "%lf,%lf,%d", &from, &every, &times) != 3 || times <= 0) {
      times = 0;
      log::warn("GDK_SURFACE_DUMP: not <from>,<every>,<times>:<addresses>");
      return;
    }
    for (const char* p = list + 1; *p;) {
      char* end = nullptr;
      if (const uint64_t a = std::strtoull(p, &end, 16)) of.push_back(a);
      if (!end || end == p) break;
      p = *end == ',' ? end + 1 : end;
    }
    log::info("d3d12x: {} surfaces are saved {} times from {:.0f} s on, every {:.0f} s (GDK_SURFACE_DUMP)", of.size(), times, from, every);
  }
  // At the end of a frame. `now_s`: since the first present.
  void frame(double now_s) {
    if (times <= 0 || now_s < from || of.empty()) return;
    --times, from = now_s + every;
    const char* base = GDK_ENV("GDK_CAPTURE_DIR");
    const std::filesystem::path dir = std::filesystem::path(base && *base ? base : ".") / "dump";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto t0 = std::chrono::steady_clock::now();
    flush_fast_batch_locked();
    complete_inflight_locked();
    size_t saved = 0;
    std::string missing;
    const auto save = [&](uint64_t a, const vkhost::compute::Image& im, int format) {
      std::vector<uint8_t> px(im.depth_aspect ? size_t(im.width) * im.height * 4 : im.bytes());
      std::string err;
      if (px.empty() || px.size() > (64u << 20)) return false;
      if (im.depth_aspect ? !vkhost::compute::download_depth(im, std::span(reinterpret_cast<float*>(px.data()), px.size() / 4), &err) : !vkhost::compute::download(im, px, &err)) return false;
      const auto name = std::format("{:07.0f}_0x{:x}_{}x{}x{}_f{}.bin", now_s * 1000, a, im.width, im.height, im.depth, format);
      if (std::FILE* f = _wfopen((dir / name).c_str(), L"wb")) std::fwrite(px.data(), 1, px.size(), f), std::fclose(f), ++saved;
      return true;
    };
    for (const uint64_t a : of) {
      const auto c = g_compose.find(a);
      const auto d = g_depth.find(a);
      bool any = c != g_compose.end() && c->second->image.image && save(a, c->second->image, int(c->second->extra_format));
      if (!any && d != g_depth.end() && d->second && d->second->image.image) any = save(a, d->second->image, int(VK_FORMAT_D32_SFLOAT));
      if (!any) missing += std::format(" 0x{:x}", a);
    }
    log::info("d3d12x: surface dump at {:.1f} s: {} saved in {:.0f} ms{}{}", now_s, saved,
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), missing.empty() ? "" : "; not there:", missing);
  }
};
