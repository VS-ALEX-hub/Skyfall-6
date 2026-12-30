// light_upscaler.inl: part of replay.cpp. GDK_UPSCALER=light (2026-12-24): one temporal pass of this layer's own (light_upscaler.h) in place of the 20 dispatches of the
// title's network upscaler. A labelled replacement, off by default: the picture is not the title's own then. The title's passes are known by their programs; the first
// one names the picture, the motion, the depth and two surfaces of the output's size, the last one the output. The first frame, and whenever something is not as
// expected, the title's own passes run.
enum class UpscalerPass : uint8_t { none, inner, first, last };
UpscalerPass upscaler_pass(uint64_t program) {
  static const std::unordered_map<uint64_t, UpscalerPass> known = {
      {0xd287a08a7bd635d7ull, UpscalerPass::inner},  // the picture's brightness, ahead of the first pass
      {0x36d79bd295d1617bull, UpscalerPass::first},
      {0x0db36416d31627d9ull, UpscalerPass::inner}, {0xe67577dda0bcc4c0ull, UpscalerPass::inner}, {0xf85cd3a737249606ull, UpscalerPass::inner},
      {0x57a131cef0ee524bull, UpscalerPass::inner}, {0xc176b5be519b107full, UpscalerPass::inner}, {0xca56a34c45b4b15dull, UpscalerPass::inner},
      {0xc033150ae64dc3f2ull, UpscalerPass::inner}, {0x12ea7c1f5ed9660dull, UpscalerPass::inner}, {0x53286bee9dceeab7ull, UpscalerPass::inner},
      {0xad64cb390e7722daull, UpscalerPass::inner}, {0xd0be77d6edc76091ull, UpscalerPass::inner}, {0x80fd5c0fb904ee77ull, UpscalerPass::inner},
      {0x6746da07f21f99baull, UpscalerPass::inner}, {0x56c1df42eedc6465ull, UpscalerPass::inner}, {0x98cbddc44605a7b5ull, UpscalerPass::inner},
      {0xd2017c7625ac3fbbull, UpscalerPass::inner}, {0xa29b4a1511131805ull, UpscalerPass::last}};
  const auto it = known.find(program);
  return it != known.end() ? it->second : UpscalerPass::none;
}
bool light_upscaler_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_UPSCALER"); return v && std::string_view(v) == "light"; }();
  return on;
}
struct LightUpscaler {
  using Tsharp = std::array<uint32_t, 8>;
  std::unique_ptr<vkhost::compute::Pipeline> pipe;
  vkhost::compute::Sampler sampler;
  Tsharp colour{}, motion{}, depth{}, history[2]{};
  LightUpscalerPush push;
  uint64_t submission = 0;
  uint32_t list = 0;
  bool open = false;       // between a first pass and its last
  bool replaces = false;   // this chain, not only watched
  bool ready = std::getenv("GDK_LAB_UPSCALER_READY") != nullptr;  // the chain before was complete and as expected
  bool mine = false;       // the history holds this pass's last picture (not the title's upscaler's)
  bool flip = false, begun = false;
  struct At720 {  // (play_low.h) GDK_PLAY_720: the pictures before at 1280x720, and the way from there into the title's surface
    std::unique_ptr<vkhost::compute::Pipeline> gather, enlarge;
    vkhost::compute::Image past[2];
    std::unique_ptr<vkhost::compute::Pipeline> scale;  // (2026-12-29, play_lay.h) GDK_PLAY_SHARP_SHORT: `gather` is the short step: the picture's scale first, the history's colour in images of its own
    vkhost::compute::Image hue[2], scales;
    bool begun = false, there = false;  // there: past[flip] holds the picture before this one
    bool flip = false;
    uint32_t pictures = 0, resets = 0, sharpened = 0, barred = 0, top = 0, bottom = 0;
    play_low::Every every;
  } at_720, at_1080;  // (2026-12-29, play_sharp.h) at_1080: GDK_PLAY_SHARP: at 1920x1080 and in one step: `gather` writes the title's surface too, and there is no `enlarge`
  uint64_t frames = 0;
  uint32_t tag = 0;  // under which its time is measured
  std::string problem;     // of the chain at hand: the title's passes run, and the next chain is only watched
} g_light;  // (g_lock)
bool pass_descriptors(const Dispatch& d, const ProgramFacts& f, lifter::gfx10::DescriptorValues& val) {
  if (!f.lean) f.lean = lean_start(f, true);
  const uint32_t user_n = (f.rsrc2 >> 1) & 0x1F;
  std::array<uint32_t, 32> user{};
  for (uint32_t i = 0; i < d.arg_dwords && 4 + i < 16; ++i) user[4 + i] = d.user[i];
  if (user_n > 4 + d.arg_dwords || !f.lean || !f.lean->plan) return false;
  lifter::gfx10::evaluate_descriptors(*f.lean->plan, std::span<const uint32_t>(user).first(std::min(user_n, 32u)), [](uint64_t a, uint32_t* w, uint32_t n) { return read_title(w, a, size_t(n) * 4); }, val);
  return true;
}
// The first pass's images and constants; empty, or what is not as expected.
std::string light_upscaler_inputs(const Dispatch& d, const ProgramFacts& f) {
  LightUpscaler& s = g_light;
  static lifter::gfx10::DescriptorValues val;  // (g_lock)
  if (!pass_descriptors(d, f, val)) return "its first pass takes its arguments in another way";
  uint32_t w[24] = {};
  const uint64_t constants = uint64_t(d.user[4]) | uint64_t(d.user[5] & 0xFFFF) << 32;
  if (d.arg_dwords < 6 || !read_title(w, constants, sizeof w)) return "no constants";
  const uint32_t W = w[16], H = w[17];
  uint32_t rw = w[19], rh = w[20];
  if (upscaler_api::g_small.load(std::memory_order_relaxed) && rw == title_size::kOwn.w && rh == title_size::kOwn.h) rw = title_size::kSmall.w, rh = title_size::kSmall.h;  // (upscaler_api.h) what is really drawn
  if (!W || !H || W > 1920 || H > 1080 || !rw || !rh || rw > W || rh > H || (rw == W && rh == H)) return std::format("constants of another layout ({}x{} from {}x{})", W, H, rw, rh);
  const auto width = [](const auto& t) { return (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1; };
  const auto height = [](const auto& t) { return ((t[2] >> 14) & 0x3FFF) + 1; };
  bool have[5] = {};
  const auto& images = f.lean->plan->images;
  for (size_t k = 0; k < images.size(); ++k) {
    const auto& t = val.images[k];
    if ((t[3] >> 28) != 9) continue;
    const uint32_t format = (t[1] >> 20) & 0x1FF;
    const bool in = width(t) >= rw && height(t) >= rh && width(t) < W, out = width(t) == W && height(t) == H;
    if (images[k].stored) { if (out && format == 71) s.history[1] = t, have[4] = true; }
    else if (in && format == 71) s.colour = t, have[0] = true;
    else if (in && format == 29) s.motion = t, have[1] = true;
    else if (in && format == 22) s.depth = t, have[2] = true;
    else if (out && format == 71) s.history[0] = t, have[3] = true;
  }
  if (have[0] && have[1] && have[2]) world::upscaled(), title_size::upscaled({rw, rh}, {width(s.colour), height(s.colour)}, {width(s.motion), height(s.motion)}, {width(s.depth), height(s.depth)});  // (GDK_PLAY_576)
  for (size_t k = 0; k < 5; ++k)
    if (!have[k]) return std::format("no {} among its first pass's images", std::array{"picture", "motion", "depth", "history", "second surface"}[k]);
  const auto number = [&](size_t k) { return std::bit_cast<float>(w[k]); };
  LightUpscalerPush& p = s.push;
  p.out_inv[0] = 1.0f / float(W), p.out_inv[1] = 1.0f / float(H), p.in_inv[0] = 1.0f / float(rw), p.in_inv[1] = 1.0f / float(rh);
  p.jitter[0] = number(6), p.jitter[1] = number(7), p.motion[0] = number(8), p.motion[1] = number(9);
  p.out_size[0] = W, p.out_size[1] = H, p.in_size[0] = rw, p.in_size[1] = rh, p.reset = w[18] != 0;
  if (!(std::abs(p.jitter[0]) <= 1.0f && std::abs(p.jitter[1]) <= 1.0f && std::abs(p.motion[0]) <= 2.0f && std::abs(p.motion[1]) <= 2.0f)) return "constants out of their range";
  return {};
}
bool light_upscaler_program(std::string& why) {
  namespace vc = vkhost::compute;
  LightUpscaler& s = g_light;
  if (s.pipe) return true;
  if (!std::exchange(s.begun, true)) {
    try {
      static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
      const auto spv = gfx::ShaderCompiler::spirv().compile(kLightUpscaler, L"main", L"cs_6_6", args);
      std::vector<vc::Binding> b;
      for (uint32_t k = 0; k < 7; ++k) b.push_back({k, k < 4 ? vc::BindingType::sampled_image : k < 6 ? vc::BindingType::storage_image : vc::BindingType::sampler});
      s.pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", b, sizeof(LightUpscalerPush), vc::kPlainSets, &why);
    } catch (const std::exception& e) {
      why = e.what();
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    s.sampler = vc::make_sampler(si);
    if (!s.pipe || !s.sampler.sampler) log::warn("replay: GDK_UPSCALER=light: its program could not be made ({}): the title's own upscaler stays", why.substr(0, 200)), s.pipe.reset();
  }
  if (!s.pipe) why = "no program";
  return s.pipe != nullptr;
}
// (2026-12-27, play_low.h) GDK_PLAY_720: the pass in two halves. The first gathers at 1280x720 into an image of ours, the second fills the title's surface of 1920x1080 from it.
bool light_small_programs(std::string& why) {
  namespace vc = vkhost::compute;
  LightUpscaler::At720& s = g_light.at_720;
  if (!std::exchange(s.begun, true)) {
    try {
      static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
      const auto make = [&](const std::string& text, std::vector<vc::Binding> b, uint32_t push) {
        const auto spv = gfx::ShaderCompiler::spirv().compile(text, L"main", L"cs_6_6", args);
        return vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", std::move(b), push, vc::kPlainSets, &why);
      };
      using T = vc::BindingType;
      const std::string gather = play_low::gather_only(kLightUpscaler);
      if (gather.empty()) why = "the text of the step behind the picture is another than expected";
      else s.gather = make(gather, {{0, T::sampled_image}, {1, T::sampled_image}, {2, T::sampled_image}, {3, T::sampled_image}, {4, T::storage_image}, {6, T::sampler}}, sizeof(LightUpscalerPush));
      if (s.gather) s.enlarge = make(play_low::kEnlarge, {{0, T::sampled_image}, {1, T::storage_image}, {2, T::sampler}}, sizeof(play_low::EnlargePush));
    } catch (const std::exception& e) {
      why = e.what();
    }
    if (s.enlarge) for (vc::Image& im : s.past) im = vc::make_image(VK_FORMAT_R16G16B16A16_SFLOAT, play_low::kWide, play_low::kHigh, 1, 0, 8, &why);
    if (!s.past[0].image || !s.past[1].image) s.enlarge.reset();
    if (s.enlarge) log::warn("replay: PLAY MODE: GDK_PLAY_720: the picture stays at 1280x720 up to the window (the interface at 1920x1080). NOT the title's own picture");
    else log::warn("replay: PLAY MODE: GDK_PLAY_720: not possible ({}): 1920x1080 as before", why.substr(0, 200));
  }
  if (!s.enlarge) why = "no program for 1280x720";
  return s.enlarge != nullptr;
}
// (2026-12-29, play_sharp.h) GDK_PLAY_SHARP: one step that gathers at the size of the title's surface, sharpens and writes it.
bool light_sharp_program(std::string& why) {
  namespace vc = vkhost::compute;
  LightUpscaler::At720& s = g_light.at_1080;
  const auto& to = g_light.push.out_size;
  if (!std::exchange(s.begun, true)) {
    if (play_lay::now().brief) try {  // (2026-12-29, play_lay.h)
      static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
      using T = vc::BindingType;
      const auto make = [&](const char* text, std::vector<vc::Binding> b) {
        const auto spv = gfx::ShaderCompiler::spirv().compile(text, L"main", L"cs_6_6", args);
        return vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", std::move(b), sizeof(LightUpscalerPush), vc::kPlainSets, &why);
      };
      s.scale = make(play_lay::kScale, {{0, T::sampled_image}, {4, T::storage_image}});
      if (s.scale) s.gather = make(play_lay::kShort, {{0, T::sampled_image}, {1, T::sampled_image}, {2, T::sampled_image}, {3, T::sampled_image}, {4, T::storage_image}, {5, T::storage_image}, {6, T::sampler}, {7, T::sampled_image}, {8, T::storage_image}, {9, T::sampled_image}});
      if (s.gather) {
        for (vc::Image& im : s.past) im = vc::make_image(VK_FORMAT_R16G16_UNORM, to[0], to[1], 1, 0, 4, &why);
        for (vc::Image& im : s.hue) im = vc::make_image(VK_FORMAT_R16G16_SFLOAT, (to[0] + 1) / 2, (to[1] + 1) / 2, 1, 0, 4, &why);
        s.scales = vc::make_image(VK_FORMAT_R32G32B32A32_SFLOAT, 1, 1, 1, 0, 16, &why);
      }
      if (s.gather && (!s.past[0].image || !s.past[1].image || !s.hue[0].image || !s.hue[1].image || !s.scales.image)) s.gather.reset();
    } catch (const std::exception& e) {
      why = e.what(), s.gather.reset();
    }
    if (play_lay::now().brief && s.gather)
      log::warn("replay: PLAY MODE: GDK_PLAY_SHARP_SHORT: the samples of {}x{} are gathered at {}x{} by the short step; the colour step {} (GDK_PLAY_LAID). NOT the title's own picture", g_light.push.in_size[0], g_light.push.in_size[1], to[0], to[1],
                play_lay::now().lines ? std::format("at {} lines, laid over its surface and sharpened by {:.0f} of 100 there", play_lay::now().lines, play_sharp::now().sharpen * 100) : std::format("at {} lines", play_sharp::now().lines));
    else if (play_lay::now().brief) log::warn("replay: PLAY MODE: GDK_PLAY_SHARP_SHORT: not possible ({}): the step as before", why.substr(0, 200)), s.scale.reset();
    if (!s.gather) {
    try {
      static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
      const auto spv = gfx::ShaderCompiler::spirv().compile(play_sharp::kGather, L"main", L"cs_6_6", args);
      std::vector<vc::Binding> b;
      for (uint32_t k = 0; k < 7; ++k) b.push_back({k, k < 4 ? vc::BindingType::sampled_image : k < 6 ? vc::BindingType::storage_image : vc::BindingType::sampler});
      s.gather = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main", b, sizeof(LightUpscalerPush), vc::kPlainSets, &why);
    } catch (const std::exception& e) {
      why = e.what();
    }
    if (s.gather) for (vc::Image& im : s.past) im = vc::make_image(VK_FORMAT_R16G16B16A16_SFLOAT, to[0], to[1], 1, 0, 8, &why);
    if (!s.past[0].image || !s.past[1].image) s.gather.reset();
    const play_sharp::Setting& p = play_sharp::now();
    if (s.gather) log::warn("replay: PLAY MODE: GDK_PLAY_SHARP: the samples of {}x{} are gathered at {}x{} and sharpened by {:.0f} of 100 (GDK_PLAY_SHARPEN), the colour step runs at {} lines (GDK_PLAY_LINES). NOT the title's own picture", g_light.push.in_size[0],
                            g_light.push.in_size[1], to[0], to[1], p.sharpen * 100, p.lines);
    else log::warn("replay: PLAY MODE: GDK_PLAY_SHARP: not possible ({}): gathered at 1280x720 as before", why.substr(0, 200));
    }
  }
  if (!s.gather || s.past[0].width != to[0] || s.past[0].height != to[1]) return why = "no program for this size", false;
  return true;
}
void light_small_tell(bool sharp) {
  LightUpscaler::At720& s = sharp ? g_light.at_1080 : g_light.at_720;
  ++s.pictures;
  if (!s.every.due()) return;
  const auto ms = [](uint32_t tag) { const auto it = g_gpu_mean_ms.find(tag); return it == g_gpu_mean_ms.end() ? -1.0 : it->second; };
  const uint32_t n = play_low::g_tone.draws.exchange(0);
  const float tone = play_low::g_tone.ms.exchange(0.0f);
  if (sharp) {
    const play_sharp::Setting& p = play_sharp::now();
    const play_sharp::Size size = play_sharp::tone_size(p);
    const auto& to = g_light.push.out_size;
    if (s.scale) {  // (2026-12-29, play_lay.h)
      const auto little = play_lay::size_of(play_lay::now().lines ? play_lay::now().lines : size.h);
      const play_lay::Tally t = std::exchange(play_lay::g_tally, {});
      log::info("replay: PLAY MODE: sharper by the short way (GDK_PLAY_SHARP_SHORT, GDK_PLAY_LAID), last {:.0f} s: {} pictures of {}x{} gathered at {}x{}, {:.2f} ms each with the pass before (as it was: 4.7 to 4.9); {} of them without a past, {} sharpened there because "
                "no colour step can be laid or not for long enough yet, {} not sharpened at all because none came where one was expected; the colour step drew the rows {} to {}, what lies outside was left out in {} pictures (GDK_PLAY_BARS); {} colour steps drawn at {}x{} ({:.2f} ms a picture) and laid over 1920x1080 ({:.2f} ms a picture); {} drawn at {} lines ({:.2f} ms a picture), because: {} "
                "times the brightness of what they read was missing, {} times something was put into it since (the last by pso {}), {} were of another kind (the last: {}), {} only waited for 16 pictures in a row that could be laid, {} times laying had failed; {} of the laid ones came as a strip or with indices; other draws into that surface {} ({:.2f} ms a picture)", s.every.seconds, s.pictures, g_light.push.in_size[0], g_light.push.in_size[1], to[0], to[1], ms(g_light.tag), std::exchange(s.resets, 0u), std::exchange(s.sharpened, 0u), std::exchange(play_lay::g_from.soft, 0u),
                s.top, s.bottom, std::exchange(s.barred, 0u), t.laid, little[0], little[1], t.small_ms / float(s.pictures), t.ms / float(s.pictures), t.whole, size.h, t.whole_ms / float(s.pictures), t.no_light, t.touched, t.by, t.other, t.why, t.waits, t.failed, t.listed, n, tone / float(s.pictures));
      s.pictures = 0;
      return;
    }
    log::info("replay: PLAY MODE: sharper (GDK_PLAY_SHARP), last {:.0f} s: {} pictures of {}x{} gathered at {}x{} and sharpened by {:.0f} of 100 in one step, {:.2f} ms each with the pass before (as before: some 1.8 at 1280x720 and 1.0 to enlarge); {} of them without a "
              "past; the colour step drawn {} times at {}x{}, {:.2f} ms each, {:.2f} a picture (at 1280x720 by its pixels {:.2f})", s.every.seconds, s.pictures, g_light.push.in_size[0], g_light.push.in_size[1], to[0], to[1], p.sharpen * 100, ms(g_light.tag),
              std::exchange(s.resets, 0u), n, size.w, size.h, n ? tone / float(n) : 0.0f, tone / float(s.pictures), tone / float(s.pictures) * float(play_low::kWide * play_low::kHigh) / float(size.w * size.h));
    s.pictures = 0;
    return;
  }
  log::info("replay: PLAY MODE: 1280x720, last {:.0f} s: {} pictures gathered at that size ({:.2f} ms each with the pass before) and enlarged for the title's surface ({:.2f} ms); the colour step drawn {} times at it, {:.2f} ms each where 1920x1080 would take {:.2f}{}",
            s.every.seconds, s.pictures, ms(g_light.tag), ms(play_low::kEnlargeTag), n, n ? tone / float(n) : 0.0f, n ? tone / float(n) * 2.25f : 0.0f, n ? "" : " (NOT AT WORK: its surface has its full size)");
  s.pictures = 0;
}
bool light_upscaler_run_small(const Dispatch& d, const LightUpscaler::Tsharp& output, bool sharp, std::string& why) {
  namespace vc = vkhost::compute;
  LightUpscaler& s = g_light;
  LightUpscaler::At720& m = sharp ? s.at_1080 : s.at_720;
  const std::vector<LightUpscaler::Tsharp> ts = {s.colour, s.motion, s.depth, output};
  ComputeImages imgs;
  if (!bind_compute_images(d.pso_id, ts, true, false, imgs, why, ts.size())) return false;
  static std::vector<VkImageView> sampled, storage;  // (g_lock)
  lean_row_views(imgs.elements, imgs.rows.data(), imgs.count, sampled, storage);
  std::array<VkImageView, 4> view{};
  for (uint32_t k = 0; k < 4; ++k) {
    for (uint32_t i = 0; i < imgs.count && !view[k]; ++i) if (imgs.rows[size_t(i) * 4] == ts[k][0] && !(imgs.rows[size_t(i) * 4 + 2] >> 16)) view[k] = k < 3 ? sampled[i] : storage[i];
    if (!view[k]) return why = std::format("image {} at 0x{:x} has no view of the kind needed", k, tsharp_address(ts[k].data())), false;
  }
  if (!batch_locked(why)) return false;
  if (g_slot_open && (g_arena_used + 8192 > kRegionBytes || g_cbatch->pending() + 1 >= vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() < 3)) submit_compute_locked();
  if (!open_slot_locked(why)) return false;
  std::string err;
  std::vector<VkImage> fresh = imgs.undefined;
  if (!m.there) fresh.push_back(m.past[0].image), fresh.push_back(m.past[1].image);
  const bool brief = sharp && m.scale != nullptr;  // (2026-12-29, play_lay.h)
  if (!m.there && brief) for (const vc::Image* im : {&m.hue[0], &m.hue[1], &m.scales}) fresh.push_back(im->image);
  if (!g_cbatch->add_image_dispatch_barrier(fresh, &err)) return why = "image barrier: " + err, false;
  for (const auto& dc : imgs.depth_clears)
    if (!g_cbatch->add_depth_clear(*dc.image, dc.depth ? &dc.depth_value : nullptr, dc.stencil ? &dc.stencil_value : nullptr, &err)) return why = "depth clear: " + err, false;
  if (!imgs.depth_clears.empty()) depth_clears_done(imgs);
  const auto image = [](uint32_t binding, VkImageView v, bool stored) {
    vc::Direct e;
    e.binding = binding, e.type = stored ? vc::BindingType::storage_image : vc::BindingType::sampled_image, e.image = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
    return e;
  };
  const auto filter = [&](uint32_t binding) {
    vc::Direct e;
    e.binding = binding, e.type = vc::BindingType::sampler, e.image = {s.sampler.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    return e;
  };
  LightUpscalerPush p = s.push;
  if (!sharp) p.out_size[0] = play_low::kWide, p.out_size[1] = play_low::kHigh, p.out_inv[0] = 1.0f / float(play_low::kWide), p.out_inv[1] = 1.0f / float(play_low::kHigh);
  else p.pad[0] = std::bit_cast<uint32_t>(play_sharp::now().sharpen), p.pad[1] = play_sharp::now().coarse, p.pad[2] = play_sharp::now().thin ? 0 : 1;
  if (!m.there) p.reset = 1;
  m.resets += p.reset;
  if (brief) {
    if (play_lay::g_from.leave(play_lay::now().lines && !play_lay::g_given_up)) p.pad[0] = 0;  // (the colour steps of the pictures before could be laid over their surface: this one's will be, and is sharpened there)
    else if (play_sharp::now().sharpen > 0) ++m.sharpened;
    const uint32_t rows = play_lay::now().bars ? play_lay::rows_word(play_lay::g_from.top, play_lay::g_from.bottom, p.out_size[1]) : 0;
    m.top = play_lay::g_from.top, m.bottom = play_lay::g_from.bottom;
    p.pad[2] |= rows, m.barred += rows != 0;
  }
  const vc::Image &was = m.past[m.flip], &now = m.past[!m.flip];
  std::vector<vc::Direct> one = {image(0, view[0], false), image(1, view[1], false), image(2, view[2], false), image(3, was.view, false), image(4, now.view, true), filter(6)};
  if (sharp) one.insert(one.end() - 1, image(5, view[3], true));
  if (brief) {
    one.push_back(image(7, m.hue[m.flip].view, false)), one.push_back(image(8, m.hue[!m.flip].view, true)), one.push_back(image(9, m.scales.view, false));
    const std::vector<vc::Direct> scale = {image(0, view[0], false), image(4, m.scales.view, true)};
    if (!g_cbatch->add_direct(*m.scale, scale, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&p), sizeof p), 1, 1, 1, &err, play_lay::kScaleTag)) return why = "batch: " + err.substr(0, 200), false;
  }
  const uint32_t side = brief ? 16 : 8;  // of a group
  if (!g_cbatch->add_direct(*m.gather, one, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&p), sizeof p), (p.out_size[0] + side - 1) / side, (p.out_size[1] + side - 1) / side, 1, &err, d.pso_id)) return why = "batch: " + err.substr(0, 200), false;
  if (brief) play_lay::g_from.put(tsharp_address(output.data()), now.view);
  else play_lay::g_from.forget();
  m.flip = !m.flip, m.there = true;  // (what comes below may fail: this picture is gathered all the same)
  const play_low::EnlargePush e{{s.push.out_inv[0], s.push.out_inv[1]}, {float(play_low::kWide), float(play_low::kHigh)}, {s.push.out_size[0], s.push.out_size[1]}};
  const std::vector<vc::Direct> two = {image(0, now.view, false), image(1, view[3], true), filter(2)};
  const uint32_t gx = (e.out_size[0] + 7) / 8, gy = (e.out_size[1] + 7) / 8;
  if (!sharp && !g_cbatch->add_direct(*m.enlarge, two, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&e), sizeof e), gx, gy, 1, &err, play_low::kEnlargeTag)) return why = "batch: " + err.substr(0, 200), false;
  std::vector<uint64_t> surfaces;
  for (const auto& t : ts) surfaces.push_back(tsharp_address(t.data()));
  note_recorded(d, {}, true, surfaces, uint64_t(gx) * gy);
  s.tag = d.pso_id, light_small_tell(sharp);
  return true;
}
// The pass itself, where the title's last one stood.
bool light_upscaler_run(const Dispatch& d, const LightUpscaler::Tsharp& output, std::string& why) {
  namespace vc = vkhost::compute;
  LightUpscaler& s = g_light;
  if (play_low::on(play_low::k720)) {
    const auto &in = s.push.in_size, &to = s.push.out_size;
    if (play_sharp::now().on && play_sharp::fits(in[0], in[1], to[0], to[1]) && light_sharp_program(why)) return light_upscaler_run_small(d, output, true, why);
    if (light_small_programs(why)) return light_upscaler_run_small(d, output, false, why);
  }
  play_lay::g_from.forget();
  const std::vector<LightUpscaler::Tsharp> ts = {s.colour, s.motion, s.depth, s.history[s.flip], s.history[!s.flip], output};
  ComputeImages imgs;
  if (!bind_compute_images(d.pso_id, ts, true, false, imgs, why, ts.size())) return false;
  static std::vector<VkImageView> sampled, storage;  // (g_lock)
  lean_row_views(imgs.elements, imgs.rows.data(), imgs.count, sampled, storage);
  static std::vector<vc::Direct> el;
  el.clear();
  for (uint32_t k = 0; k < 6; ++k) {
    VkImageView view = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < imgs.count && !view; ++i)
      if (imgs.rows[size_t(i) * 4] == ts[k][0] && !(imgs.rows[size_t(i) * 4 + 2] >> 16)) view = k < 4 ? sampled[i] : storage[i];  // (not one the host keeps smaller)
    if (!view) return why = std::format("image {} at 0x{:x} has no view of the kind needed", k, tsharp_address(ts[k].data())), false;
    vc::Direct& e = el.emplace_back();
    e.binding = k, e.type = k < 4 ? vc::BindingType::sampled_image : vc::BindingType::storage_image, e.image = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
  }
  vc::Direct& smp = el.emplace_back();
  smp.binding = 6, smp.type = vc::BindingType::sampler, smp.image = {s.sampler.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
  if (!batch_locked(why)) return false;
  if (g_slot_open && (g_arena_used + 8192 > kRegionBytes || g_cbatch->pending() >= vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() == 0)) submit_compute_locked();
  if (!open_slot_locked(why)) return false;
  std::string err;
  if (!g_cbatch->add_image_dispatch_barrier(imgs.undefined, &err)) return why = "image barrier: " + err, false;
  for (const auto& dc : imgs.depth_clears)
    if (!g_cbatch->add_depth_clear(*dc.image, dc.depth ? &dc.depth_value : nullptr, dc.stencil ? &dc.stencil_value : nullptr, &err)) return why = "depth clear: " + err, false;
  if (!imgs.depth_clears.empty()) depth_clears_done(imgs);
  const uint32_t gx = (s.push.out_size[0] + 7) / 8, gy = (s.push.out_size[1] + 7) / 8;
  if (!g_cbatch->add_direct(*s.pipe, el, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&s.push), sizeof s.push), gx, gy, 1, &err, d.pso_id)) return why = "batch: " + err.substr(0, 200), false;
  std::vector<uint64_t> surfaces;
  for (const auto& t : ts) surfaces.push_back(tsharp_address(t.data()));
  note_recorded(d, {}, true, surfaces, uint64_t(gx) * gy);
  return true;
}
// Whether this dispatch is a pass of the title's upscaler that needs nothing more: replaced, or left out because the chain is.
bool light_upscaler(const Dispatch& d, const ProgramFacts& f) {
  if (!light_upscaler_on() || !d.program_hash) return false;
  const UpscalerPass pass = upscaler_pass(d.program_hash);
  LightUpscaler& s = g_light;
  if (pass == UpscalerPass::none) return s.open && s.replaces && d.submission == s.submission && d.list == s.list && d.pso_slot == 67 && !f.images;  // an inner pass not on the list
  static std::string told;  // (g_lock)
  const auto say = [](const std::string& what) { if (!what.empty() && what != told) log::warn("replay: GDK_UPSCALER=light: the title's own upscaler runs: {}", what), told = what; };
  if (pass == UpscalerPass::inner) return s.open ? s.replaces && d.submission == s.submission && d.list == s.list : s.ready;
  std::string why;
  if (pass == UpscalerPass::first) {
    s.problem = light_upscaler_inputs(d, f);
    if (s.problem.empty() && !light_upscaler_program(why)) s.problem = why;
    say(s.problem);
    s.open = true, s.submission = d.submission, s.list = d.list;
    s.replaces = s.ready && s.problem.empty();
    if (!s.mine) s.push.reset = 1;
    s.mine = false;
    return s.replaces;
  }
  const bool whole = s.open && d.submission == s.submission && d.list == s.list;
  const bool replaces = whole && s.replaces;
  s.open = false, s.ready = false;
  if (!whole || !s.problem.empty()) return false;
  static lifter::gfx10::DescriptorValues val;  // (g_lock)
  LightUpscaler::Tsharp output{};
  uint32_t found = 0;
  if (pass_descriptors(d, f, val))
    for (size_t k = 0; k < f.lean->plan->images.size(); ++k) {
      const auto& t = val.images[k];
      if (!f.lean->plan->images[k].stored || (t[3] >> 28) != 9 || t[0] == s.history[0][0] || t[0] == s.history[1][0] || ((t[1] >> 20) & 0x1FF) != 132) continue;
      if (t[0] != output[0]) output = t, ++found;
    }
  if (found != 1) return say(std::format("{} outputs in its last pass", found)), false;
  if (!replaces) return s.ready = true, false;  // watched: the title's own passes made this frame, the next one is replaced
  if (!light_upscaler_run(d, output, why)) {
    log::warn("replay: GDK_UPSCALER=light: one frame without an upscaled picture: {}", why);
    return false;
  }
  s.flip = !s.flip, s.ready = s.mine = true;
  vkhost::g_inside_height.store(uint32_t(s.push.in_size[1]), std::memory_order_relaxed);  // for the info strip
  if (const uint64_t n = ++s.frames; n == 1 || (n >= 64 && (n & (n - 1)) == 0))
    log::info("replay: GDK_UPSCALER=light: this layer's own temporal upscaler instead of the title's (a labelled replacement: the picture is not the title's own), {} frames so far; "
              "{}x{} to {}x{}, jitter {:.3f} {:.3f}{}", n, s.push.in_size[0], s.push.in_size[1], s.push.out_size[0], s.push.out_size[1], s.push.jitter[0], s.push.jitter[1],
              s.push.reset ? ", a new scene" : "");
  return true;
}
