// play_lay.inl: part of d3d12x.cpp (2026-12-29, play_lay.h). GDK_PLAY_LAID: the title's colour step goes into an image of 1280x720 beside its surface, and one more draw lays it over the surface by the brightness of the full picture.
struct Laying {
  std::shared_ptr<vkhost::compute::Pipeline> pipe;
  std::vector<vkhost::compute::Direct> bound;  // what the title's vertex program reads, and the three of ours
  play_lay::Part part;
  const vkhost::compute::Image* little = nullptr;
  const vkhost::compute::Image& image() const { return *little; }
};
constexpr float kLayClear[4] = {};
// (g_compose_lock) Whether this draw is such a step, and can be laid; then its smaller image, and all the second draw needs. `given`: the draw's own descriptors.
play_lay::Step lay_apart(const vkhost::compute::Pipeline& pipe, const ComposeTarget& slot, uint32_t W, uint32_t H, const std::vector<std::array<uint32_t, 8>>& textures, const std::vector<vkhost::compute::Direct>& given, const VkRect2D* rect,
               const float* view, Laying& to, const char* unlike) {  // unlike: play_lay::unlike() of the draw
  namespace vc = vkhost::compute;
  using play_lay::Step;
  if ((!play_low::tone_surface(slot.image.width, slot.image.height, uint32_t(slot.image.format), slot.image.levels) && !play_low::tone_image(slot.image.width, slot.image.height, uint32_t(slot.image.format), W, H)) || pipe.ps_bytes < 32768) return Step::none;
  play_lay::From& from = play_lay::g_from;
  const bool reads = from.address && std::any_of(textures.begin(), textures.end(), [&](const auto& t) { return tsharp_address(t.data()) == from.address; });
  bool known = false;
  to.pipe = play_lay::g_pipes.find(&pipe, known);
  if (!known && !reads) return Step::none;  // (some other draw into that surface)
  play_lay::Tally& tally = play_lay::g_tally;
  const auto other = [&](const char* why) { return ++tally.other, tally.why = why, Step::whole; };
  if (unlike) return other(unlike);
  if (reads) from.drew(play_lay::rows_of(view, rect, slot.image.height));
  if (!play_lay::now().lines) return Step::whole;
  if (play_lay::g_given_up) return ++tally.failed, Step::whole;
  if (!reads || !from.light) return ++tally.no_light, Step::whole;
  if (from.touched) return ++tally.touched, tally.by = from.by, Step::whole;
  if (!to.pipe) return other("there is no program that lays it");
  if (W != slot.image.width || H != slot.image.height) return other("its surface has another size than the title's");
  struct Mine {
    vc::Image image;
    vc::Sampler sampler;
    std::string why;
    Mine() {
      const auto size = play_lay::size_of(play_lay::now().lines);
      image = vc::make_color_target(VK_FORMAT_A2B10G10R10_UNORM_PACK32, size[0], size[1], 4, &why);
      VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
      si.magFilter = si.minFilter = VK_FILTER_LINEAR;
      si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      sampler = vc::make_sampler(si);
      if (image.image && sampler.sampler) log::warn("d3d12x: PLAY MODE: GDK_PLAY_LAID: the colour step is drawn at {}x{} and laid over its surface of 1920x1080 by the brightness of the full picture. NOT the title's own picture", size[0], size[1]);
      else log::warn("d3d12x: PLAY MODE: GDK_PLAY_LAID: not possible ({}): the colour step stays at 1920x1080", why.substr(0, 200));
    }
  };
  static Mine& mine = *new Mine;  // (as the other images: they end with the process)
  if (!mine.image.image || !mine.sampler.sampler) return ++tally.failed, Step::whole;
  to.little = &mine.image, to.part = play_lay::part_of(view, rect, slot.image.width, slot.image.height, mine.image.width, mine.image.height);
  to.bound.clear();
  for (const vc::Direct& d : given) if (d.binding < play_lay::kSmall && std::any_of(to.pipe->bindings.begin(), to.pipe->bindings.end(), [&](const vc::Binding& b) { return b.binding == d.binding; })) to.bound.push_back(d);
  const auto image = [&](uint32_t binding, VkImageView v) { vc::Direct& d = to.bound.emplace_back(); d.binding = binding, d.type = vc::BindingType::sampled_image, d.image = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL}; };
  image(play_lay::kSmall, mine.image.view), image(play_lay::kLight, from.light);
  vc::Direct& s = to.bound.emplace_back();
  s.binding = play_lay::kFilter, s.type = vc::BindingType::sampler, s.image = {mine.sampler.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
  if (to.bound.size() != to.pipe->bindings.size() || !std::all_of(to.pipe->bindings.begin(), to.pipe->bindings.end(), [&](const vc::Binding& b) { return std::any_of(to.bound.begin(), to.bound.end(), [&](const vc::Direct& d) { return d.binding == b.binding && d.type == b.type; }); }))
    return other("what its vertex program reads is not all there");
  from.fits = true;
  return from.sharp ? (++tally.waits, Step::whole) : Step::laid;
}
// (g_compose_lock) The second draw, right behind the first. False: the surface did not get this picture's colours; no colour step is laid from then on.
bool lay_over(vkhost::compute::Batch& batch, Laying& l, ComposeTarget& slot, uint32_t vertices, std::span<const uint32_t> indices, const float* clear, const VkRect2D* rect, const float* view, std::string& err) {
  batch.direct_take(l.bound);
  batch.use_count(~0u), batch.count_samples(0);
  play_lay::Tally& tally = play_lay::g_tally;
  const float range[2] = {l.part.range, l.part.range};  // (its vertex program puts everything at depth 0, and there is no depth image)
  if (!batch.draw(*l.pipe, {}, slot.image, vertices, indices, slot.cleared ? nullptr : clear, {}, &err, rect, {}, range, 1, nullptr, nullptr, 0, nullptr, view)) {
    ++tally.failed, play_lay::g_given_up = true;
    log::warn("d3d12x: PLAY MODE: GDK_PLAY_LAID: a colour step was not laid over its surface: {}: from now on they are all drawn at 1920x1080", err);
    return false;
  }
  ++tally.laid, tally.listed += !indices.empty(), tally.ms += l.pipe->cost->load() * float(slot.image.width) * float(slot.image.height) / 1e6f;
  play_lay::g_from.laid = true;
  return true;
}
// lean_draws.cpp: the pipeline that lays, with the vertex program of the colour step. Null and the reason in `why`: none.
