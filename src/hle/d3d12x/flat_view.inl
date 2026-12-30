// flat_view.inl (included by d3d12x.cpp after compose_planes_locked) - (2026-12-25) the flat-colour view: what the title draws its colours into, before
// any light is added, on the screen in place of the finished picture. F9 in the game window switches, GDK_VIEW=flat starts with it. Only the last step before the window
// changes: everything is drawn and lit as always, so its speed is that of the ordinary picture. Where nothing was drawn (sky, holes) the finished picture stays.
// Which surface that is, is told by its role: colour target 0 of the draws that fill at least four at once, the largest one of the picture (reflections are smaller).
struct FlatColours {
  uint64_t address = 0, area = 0, present = 0;  // the largest so far, and in which picture
};
FlatColours g_flat_colours;     // (g_compose_lock)
uint64_t g_flat_presents = 0;   // pictures shown so far (g_compose_lock)
void note_flat_colours_locked(uint64_t address, uint32_t w, uint32_t h) {
  FlatColours& f = g_flat_colours;
  const uint64_t area = uint64_t(w) * h;
  if (f.present != g_flat_presents || area > f.area) f = {address, area, g_flat_presents};
}
// The surface of the picture that is about to be shown; null: this picture has none (menus, videos), or it is no plain 8-bit one.
const vkhost::compute::Image* flat_colours_locked() {
  const FlatColours& f = g_flat_colours;
  if (!f.address || f.present + 1 < g_flat_presents) return nullptr;  // (one picture may pass without a new one)
  const auto it = g_compose.find(f.address);
  if (it == g_compose.end() || !it->second->cleared || !it->second->image.image) return nullptr;
  const vkhost::compute::Image& im = it->second->image;
  return it->second->extra_format == VK_FORMAT_UNDEFINED && im.texel_bytes == 4 ? &im : nullptr;
}
// `lit` with the flat colours over it, in a picture of its own of the same size; null: not possible (`err`)
const vkhost::compute::Image* flat_over_locked(const vkhost::compute::Image& lit, const vkhost::compute::Image& flat, std::string& err) {
  namespace vc = vkhost::compute;
  static std::unique_ptr<vc::Pipeline> copy_pipe, flat_pipe;
  static vc::Sampler sampler{};
  static vc::Image out;
  static bool failed = false;
  if (failed) return nullptr;
  if (!copy_pipe) {
    const char* vs =
        "struct O { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
        "O main(uint id : SV_VertexID) { O o; float2 uv = float2((id << 1) & 2, id & 2); o.uv = uv;\n"
        "  o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0); return o; }\n";
    const char* head = "[[vk::binding(0, 0)]] Texture2D<float4> t;\n[[vk::binding(1, 0)]] SamplerState s;\n";
    const char* copy_ps = "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0 { return t.SampleLevel(s, uv, 0.0); }\n";
    // smoothed by hand from four texels: one that nothing was drawn to counts as see-through, not as black
    const char* flat_ps =
        "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0 {\n"
        "  uint w, h; t.GetDimensions(w, h);\n"
        "  const float2 p = uv * float2(w, h) - 0.5; const float2 f = p - floor(p); const int2 i = int2(floor(p));\n"
        "  float4 sum = 0;\n"
        "  for (int k = 0; k < 4; ++k) {\n"
        "    const int2 o = int2(k & 1, k >> 1);\n"
        "    const float4 c = t.Load(int3(clamp(i + o, int2(0, 0), int2(w - 1, h - 1)), 0));\n"
        "    if (any(c != 0)) sum += float4(c.rgb, 1) * ((o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y));\n"
        "  }\n"
        "  return sum;\n}\n";
    try {
      const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3"};
      const auto words = [&](const std::string& text, const wchar_t* profile) {
        const auto b = gfx::ShaderCompiler::spirv().compile(text, L"main", profile, args);
        std::vector<uint32_t> w(b.size() / 4);
        std::memcpy(w.data(), b.data(), w.size() * 4);
        return w;
      };
      const auto v = words(vs, L"vs_6_6");
      const std::vector<vc::Binding> bindings = {{0, vc::BindingType::sampled_image, 1}, {1, vc::BindingType::sampler, 1}};
      VkPipelineColorBlendAttachmentState blend{};
      blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
      copy_pipe = vc::create_graphics(v, words(std::string(head) + copy_ps, L"ps_6_6"), bindings, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &blend);
      blend.blendEnable = VK_TRUE;
      blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
      flat_pipe = vc::create_graphics(v, words(std::string(head) + flat_ps, L"ps_6_6"), bindings, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &blend);
    } catch (const std::exception& e) {
      err = e.what();
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = VK_LOD_CLAMP_NONE;
    sampler = vc::make_sampler(si);
    if (!copy_pipe || !flat_pipe || !sampler.sampler) {
      failed = true;
      log::warn("d3d12x: the flat-colour view is not possible: {}", err);
      return nullptr;
    }
  }
  if (!out.image || out.width != lit.width || out.height != lit.height) {
    if (out.image) vc::finish_layers(), vkhost::present::wait_idle(), shots_over();
    out = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, lit.width, lit.height, 4, &err);
    if (!out.image) return nullptr;
  }
  return vc::lay_over(*copy_pipe, *flat_pipe, out, lit.view, flat.view, sampler.sampler, &err) ? &out : nullptr;
}
