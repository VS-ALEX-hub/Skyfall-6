// see_box_depth.inl (2026-12-29), part of replay.cpp inside no_rays_at_work, ahead of light: the depth of a picture on its way back to the processor, a number for each 8 x 8 pixels, the farthest in them, and
// whether something in them moved by itself: of 16 of the 64 pixels the title's motion is held against what the camera alone makes of the depth (see_box_look.h, moved_itself(): the same text). One small dispatch where our cheap
// light stands (the surfaces are all drawn there, and the motion), 9,216 numbers at 1024 x 576. Nobody waits: see_box_collect() takes what is done.
constexpr uint32_t kFarSlots = 4, kFarMost = 160 * 90;
struct FarDepth {
  std::unique_ptr<vkhost::compute::Pipeline> pipe;
  vkhost::compute::Buffer to;
  bool begun = false, ready = false;
} g_far;  // (g_lock)
constexpr char kFarText[] = R"(
struct Push { float4 x, y, w; uint2 size, tiles; float2 lens; float unit; uint at; };
[[vk::push_constant]] Push P;
[[vk::binding(0, 0)]] Texture2D<float4> deep;
[[vk::binding(1, 0)]] RWByteAddressBuffer to;
[[vk::binding(2, 0)]] Texture2D<float4> motion;
[numthreads(8, 8, 1)] void far_tiles(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= P.tiles)) return;
  float f = 1.0;
  uint off = 0;
  const float2 half_ = float2(P.size) * 0.5;
  for (uint y = 0; y < 8; ++y)
    for (uint x = 0; x < 8; ++x) {
      const uint2 at = min(id.xy * 8 + uint2(x, y), P.size - 1);
      const float d = deep.Load(int3(at, 0)).x;
      f = min(f, d);
      if ((y & 1) || ((x ^ (y >> 1)) & 1) || !(d > 0.0)) continue;  // (the sky is open anyway)
      const float3 n = float3((float2(at) + 0.5) / half_ - 1.0, 1.0) * float3(1.0, -1.0, 1.0);
      const float4 v = float4(n, (d - P.lens.x) / P.lens.y);
      const float w = dot(P.w, v);
      const float2 by = (float2(dot(P.x, v), dot(P.y, v)) / w - n.xy) * float2(half_.x, -half_.y), m = motion.Load(int3(at, 0)).xy;
      const float most = 0.5 + length(by) / 512.0;
      if (!(w > 0.0 && length(by - m) <= most)) off |= 0x80000000u;
      if (!(w > 0.0 && length(by - m * P.unit) <= most)) off |= 0x40000000u;
    }
  to.Store(P.at + (id.y * P.tiles.x + id.x) * 4, (asuint(max(f, 0.0)) & 0x3FFFFFFFu) | off);
}
)";
struct FarPush { float still[12]; uint32_t size[2], tiles[2]; float lens[2], unit; uint32_t at; };
static_assert(sizeof(FarPush) == 80);
FarPush far_push(const see_box::Still& s, uint32_t W, uint32_t H, uint32_t slot) {
  FarPush p{{}, {W, H}, {(W + 7) / 8, (H + 7) / 8}, {s.a, s.b}, float(W) / 1280, slot * kFarMost * 4};
  std::copy_n(s.m, 12, p.still);
  return p;
}
bool far_program(std::string& why) {
  namespace vc = vkhost::compute;
  using B = vc::BindingType;
  FarDepth& f = g_far;
  if (std::exchange(f.begun, true)) return f.ready ? true : (why = "no program", false);
  try {
    static const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = gfx::ShaderCompiler::spirv().compile(kFarText, L"far_tiles", L"cs_6_6", args);
    f.pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "far_tiles", {{0, B::sampled_image}, {1, B::storage_buffer}, {2, B::sampled_image}}, sizeof(FarPush), vc::kPlainSets, &why);
  } catch (const std::exception& e) {
    why = e.what();
  }
  f.to = vc::make_buffer(VkDeviceSize(kFarSlots) * kFarMost * 4, false, true);
  f.ready = f.pipe && f.to.buffer && f.to.map;
  if (!f.ready && why.empty()) why = "no memory";
  return f.ready;
}
// `ahead`: what the light's constants say the camera looks along.
void small_depth(const Dispatch& d, const State::Tsharp& depth, const State::Tsharp& motion, uint32_t W, uint32_t H, const float* ahead) {
  namespace vc = vkhost::compute;
  if (!see_box::mode()) return;
  see_box::State& s = see_box::state();
  std::string why;
  const auto go = [&] {
    const see_box::State::Seen* const v = s.looks_along(ahead);
    if (!v) return ++s.no_view, why = std::format("none of the {} views of this picture's draws looks along the light's", s.views.size()), false;
    const see_box::Still still = see_box::still(v->view);
    if (!still.good) return ++s.no_view, why = "the view's constants do not say where the picture before was seen from: nobody knows what moves", false;
    if (!far_program(why)) return false;
    see_box::State::Sent n;
    std::array<bool, kFarSlots> taken{};
    for (const auto& x : s.sent) taken[x.slot] = true;
    while (n.slot < kFarSlots && taken[n.slot]) ++n.slot;
    if (n.slot == kFarSlots) return ++s.none_free, true;
    const FarPush p = far_push(still, W, H, n.slot);
    if (p.tiles[0] * p.tiles[1] > kFarMost) return why = "a view of this size has no room", false;
    if (!batch_locked(why)) return false;
    if (g_slot_open && (g_arena_used + 8192 > kRegionBytes || g_cbatch->pending() >= vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() == 0)) submit_compute_locked();
    ComputeImages imgs;
    const std::vector<State::Tsharp> ts{depth, motion};
    if (!bind_compute_images(d.pso_id, ts, true, false, imgs, why, ts.size())) return false;
    static std::vector<VkImageView> sampled, storage;  // (g_lock)
    lean_row_views(imgs.elements, imgs.rows.data(), imgs.count, sampled, storage);
    VkImageView view = VK_NULL_HANDLE, moves = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < imgs.count; ++i) {
      if (imgs.rows[size_t(i) * 4 + 2] >> 16) continue;
      if (!view && imgs.rows[size_t(i) * 4] == depth[0]) view = sampled[i];
      if (!moves && imgs.rows[size_t(i) * 4] == motion[0]) moves = sampled[i];
    }
    if (!view || !moves) return why = view ? "the motion has no view" : "the depth has no view", false;
    if (!open_slot_locked(why)) return false;
    std::vector<vc::Direct> el(3);
    el[0].binding = 0, el[0].type = vc::BindingType::sampled_image, el[0].image = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    el[1].binding = 1, el[1].type = vc::BindingType::storage_buffer, el[1].buffer = {g_far.to.buffer, g_far.to.offset, VkDeviceSize(kFarSlots) * kFarMost * 4};
    el[2].binding = 2, el[2].type = vc::BindingType::sampled_image, el[2].image = {VK_NULL_HANDLE, moves, VK_IMAGE_LAYOUT_GENERAL};
    std::string err;
    if (!g_cbatch->add_image_dispatch_barrier(imgs.undefined, &err)) return why = "image barrier: " + err, false;
    for (const auto& dc : imgs.depth_clears)
      if (!g_cbatch->add_depth_clear(*dc.image, dc.depth ? &dc.depth_value : nullptr, dc.stencil ? &dc.stencil_value : nullptr, &err)) return why = "depth clear: " + err, false;
    if (!imgs.depth_clears.empty()) depth_clears_done(imgs);
    if (!g_cbatch->add_direct(*g_far.pipe, el, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&p), sizeof p), (p.tiles[0] + 7) / 8, (p.tiles[1] + 7) / 8, 1, &err, kTag + 100)) return why = "batch: " + err.substr(0, 200), false;
    g_touched.clear();
    note_recorded(d, {}, true, {}, uint64_t((p.tiles[0] + 7) / 8) * ((p.tiles[1] + 7) / 8));
    n.ticket = g_cbatch->last_ticket() + 1, n.address = v->depth, n.view = v->view, n.width = W, n.height = H, n.picture = s.picture, n.said = std::move(s.said);
    s.sent.push_back(std::move(n));
    return true;
  };
  if (!go() && s.problem != why) s.problem = why, log::warn("replay: GDK_PLAY_SEE_BOX: the depth does not come back: {}", why);
  s.views.clear(), s.said.clear(), s.hidden = 0, ++s.picture, s.judged = false;
}
