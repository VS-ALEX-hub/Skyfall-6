// title_copy_host.inl (2026-12-26): list slots 85 and 86 (title_copy.h): what they are given, kept with the list, and the copies in which one side has an image of ours.
// Included by d3d12x.cpp. GDK_TITLE_COPIES=0: they are passed over, as before; the log then still says what they would have done.
bool copy_side_resource(uint64_t resource, TitleCopySide& s) {
  uint64_t table = 0;  // (nothing is believed: the first word has to be our table of a resource's methods)
  if (resource <= 0x10000 || (resource & 7) || !copy_from_title_raw(&table, reinterpret_cast<const void*>(resource), 8) || table != uint64_t(uintptr_t(g_resource_table.data()))) return false;
  return resource_facts(resource, s.address, s.desc) && s.address;
}
uint32_t copy_levels(const D3D12_RESOURCE_DESC& d) {
  return d.MipLevels ? d.MipLevels : vkhost::compute::full_chain(uint32_t(d.Width), d.Height);
}
uint32_t copy_layers(const D3D12_RESOURCE_DESC& d) { return d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1u : std::max<uint32_t>(1, d.DepthOrArraySize); }
bool copy_side(uint64_t location, TitleCopySide& s) {
  D3D12_TEXTURE_COPY_LOCATION l{};
  if (location <= 0x10000 || (location & 7) || !copy_from_title_raw(&l, reinterpret_cast<const void*>(location), sizeof l)) return false;
  if (uint32_t(l.Type) > 1 || !copy_side_resource(uint64_t(uintptr_t(l.pResource)), s)) return false;
  s.type = uint32_t(l.Type);
  const bool buffer = s.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
  if (s.type) return s.foot = l.PlacedFootprint, buffer && s.foot.Footprint.Width && s.foot.Footprint.Height && s.foot.Footprint.RowPitch && s.foot.Offset < s.desc.Width;
  return s.subresource = l.SubresourceIndex, !buffer && s.subresource < copy_levels(s.desc) * copy_layers(s.desc) * 2;  // (2: a depth buffer's stencil is a plane of its own)
}
void keep_title_copy(void* list, uint32_t slot, const TitleCopy& t) {
  RecordHold hold(list);
  ListRecord& r = *hold;
  if (r.commands.empty() || r.commands.back().slot != slot || r.pool.size() > UINT32_MAX - 1 - sizeof t) return;
  const size_t at = r.pool.size();
  r.pool.resize(at + sizeof t);
  std::memcpy(r.pool.data() + at, &t, sizeof t);
  r.commands.back().pool = uint32_t(at);
}
HRESULT STDMETHODCALLTYPE list_copy_texture_region(void* self, uint64_t dst, uint64_t x, uint64_t y, uint64_t z, uint64_t src, uint64_t box, uint64_t flags) {
  record_call(self, 85, dst, x, y, z);
  observe_list_call(85, dst, x, y, z);
  TitleCopy t{};
  t.x = uint32_t(x), t.y = uint32_t(y), t.z = uint32_t(z), t.flags = uint32_t(flags);
  t.boxed = box != 0;
  if (copy_side(dst, t.dst) && copy_side(src, t.src) && (!t.boxed || (box > 0x10000 && copy_from_title_raw(&t.box, reinterpret_cast<const void*>(box), sizeof t.box)))) keep_title_copy(self, 85, t);
  return S_OK;
}
HRESULT STDMETHODCALLTYPE list_copy_resource(void* self, uint64_t dst, uint64_t src, uint64_t flags, uint64_t d) {
  record_call(self, 86, dst, src, flags, d);
  observe_list_call(86, dst, src, flags, d);
  TitleCopy t{};
  t.whole = true, t.flags = uint32_t(flags);
  if (copy_side_resource(dst, t.dst) && copy_side_resource(src, t.src)) keep_title_copy(self, 86, t);
  return S_OK;
}

// ---- surfaces that stand for a resource only because something of ours was copied into it (of_copy) ----
// Readers find a surface by its address alone. One made for a texture the GPU only reads would hide whatever the title puts there later, for good. The title's threads note where a resource
// is made; the replay thread takes such a surface out of the tables before its next command if the new one is another. The object stays, without contents or image: remembered rows
// (SeenRow, LeanRowsKept) point to it, and see that it does not hold any more. Not noticed: memory the title fills without making a resource.
struct CopyClaims {
  std::mutex m;
  std::unordered_set<uint64_t> of, again;  // where there is one; those of them where a resource was made since
  std::atomic<bool> any{false};
} g_copy_claims;
std::vector<std::unique_ptr<ComposeTarget>> g_copies_gone;     // (g_compose_lock)
std::vector<std::unique_ptr<DepthTarget>> g_depth_copies_gone;
void note_resource_made(uint64_t address) {  // any thread
  std::lock_guard g(g_copy_claims.m);
  if (g_copy_claims.of.contains(address)) g_copy_claims.again.insert(address), g_copy_claims.any.store(true, std::memory_order_release);
}
void claim_copy_locked(uint64_t address, uint64_t& of_copy) {
  of_copy = title_description(address) | 1;
  std::lock_guard g(g_copy_claims.m);
  g_copy_claims.of.insert(address);
}
void drop_stale_copies_locked() {
  std::vector<uint64_t> at;
  {
    std::lock_guard g(g_copy_claims.m);
    at.assign(g_copy_claims.again.begin(), g_copy_claims.again.end());
    g_copy_claims.again.clear(), g_copy_claims.any.store(false, std::memory_order_relaxed);
  }
  const auto away = [](vkhost::compute::Image& im) { if (im.image) g_depth_old.emplace_back(vkhost::present::presented(), std::move(im)), im = {}; };  // (gone 8 presents later)
  const auto colour = [&](uint64_t key) {
    const auto c = g_compose.find(key);
    if (c == g_compose.end()) return;
    c->second->cleared = false, c->second->of_copy = 0, away(c->second->image);
    g_copies_gone.push_back(std::move(c->second)), g_compose.erase(c);
  };
  const auto depth = [&](std::unique_ptr<DepthTarget>& d) {
    d->of_copy = 0, d->clear_pending = false, away(d->image), away(d->store[0]), away(d->store[1]);
    g_depth_copies_gone.push_back(std::move(d));
  };
  for (const uint64_t address : at) {
    const uint64_t now = title_description(address) | 1;
    bool gone = false;
    if (const auto c = g_compose.find(address); c != g_compose.end() && c->second->of_copy && c->second->of_copy != now) {
      for (uint64_t level = 15; level; --level) colour(address | level << 8);  // (views of its smaller levels: level_of)
      colour(address), gone = true;
    }
    if (const auto d = g_depth.find(address); d != g_depth.end() && d->second->of_copy && d->second->of_copy != now) depth(d->second), g_depth.erase(d), gone = true;
    for (auto s = g_depth_sizes.lower_bound({address, 0u, 0u}); s != g_depth_sizes.end() && std::get<0>(s->first) == address;)
      if (s->second.depth && s->second.depth->of_copy && s->second.depth->of_copy != now) depth(s->second.depth), s = g_depth_sizes.erase(s), gone = true;
      else ++s;
    if (!gone) continue;
    {
      std::lock_guard g(g_copy_claims.m);
      g_copy_claims.of.erase(address);
    }
    static uint64_t n = 0;
    if (++n <= 32 || !(n & (n - 1))) log::info("d3d12x: title copy: at 0x{:x} the title has made another resource; what was copied there does not stand for it any more (#{})", address, n);
  }
}
void drop_stale_copies() {  // the replay thread, no lock held
  if (!g_copy_claims.any.load(std::memory_order_acquire)) return;
  std::lock_guard g(g_compose_lock);
  drop_stale_copies_locked();
}

// ---- the replay --------------------------------------------------------------------------------
struct CopyHostSide {
  ComposeTarget* colour = nullptr;
  DepthTarget* depth = nullptr;
  explicit operator bool() const { return colour || depth; }
};
// (g_compose_lock) The image of ours a side of a copy stands for, none when its texels are in the title's memory.
CopyHostSide copy_host_side_locked(const TitleCopySide& s) {
  CopyHostSide h;
  if (s.type || s.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return h;
  if (uint32_t(s.desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) {
    const uint32_t k = std::max(1u, depth_reduction(s.desc.Width, s.desc.Height));
    depth_sized_locked(s.address, uint32_t(s.desc.Width) / k, s.desc.Height / k, false);
  }
  const auto d = g_depth.find(s.address);
  const auto c = g_compose.find(s.address);
  const bool colour = c != g_compose.end() && c->second->image.image, depth = d != g_depth.end() && (d->second->image.image || d->second->clear_pending);
  // (a copy of a depth buffer lies among the depth surfaces although the title's resource for it is a plain one; a resource that can be drawn into or stored to is a colour surface)
  const bool plain = !(uint32_t(s.desc.Flags) & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
  if (depth && ((uint32_t(s.desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) || plain || !colour)) h.depth = d->second.get();
  else if (colour) h.colour = c->second.get();
  return h;
}
// (g_compose_lock) A surface for a resource that something of ours is copied into, as a program that stores to it makes one (bind_compute_images).
std::unique_ptr<ComposeTarget> copy_surface_for(const D3D12_RESOURCE_DESC& d, std::string& err) {
  namespace vc = vkhost::compute;
  const bool srgb = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, rgba8 = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM || d.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS || srgb;
  VkFormat ef = VK_FORMAT_UNDEFINED;
  uint32_t eb = 0;
  if (!rgba8 && !extra_target_format(uint32_t(d.Format), ef, eb)) return err = std::format("no surface of DXGI {}", int(d.Format)), nullptr;
  if (d.Width > 4096 || d.Height > 4096 || uint64_t(d.Width) * d.Height > 1920ull * 1080) return err = "over the budget of a surface", nullptr;
  auto made = std::make_unique<ComposeTarget>();
  const bool volume = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D, layers = !volume && d.DepthOrArraySize > 1;
  if (volume || layers) made->image = vc::make_image(rgba8 ? VK_FORMAT_R8G8B8A8_UNORM : ef, uint32_t(d.Width), d.Height, d.DepthOrArraySize, layers ? 2u : 1u, rgba8 ? 4u : eb, &err);
  else made->image = make_title_host_target(uint32_t(d.Width), d.Height, err, rgba8, srgb, false, rgba8 ? VK_FORMAT_UNDEFINED : ef, eb, surface_levels(d));  // (an sRGB T# may read any RGBA8 one)
  if (!made->image.image || made->image.width != d.Width || made->image.height != d.Height) return err = err.empty() ? "not at its size" : err, nullptr;
  made->extra_format = rgba8 ? VK_FORMAT_UNDEFINED : ef;
  made->alpha_one = d.Format == DXGI_FORMAT_R9G9B9E5_SHAREDEXP, made->bgr_order = d.Format == DXGI_FORMAT_B5G5R5A1_UNORM;
  return made;
}
constexpr uint32_t kGpuWrites = uint32_t(D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) | uint32_t(D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) | uint32_t(D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
// (2026-12-26) Rows into a resource the GPU writes, before anything of ours named it: its image is made now. The first dispatch that names it would make an empty one over them
// (bind_compute_images), and in a lay-out without addresses there is no other place for them. Not where they are only a part of a lay-out with addresses: the rest may stand in memory.
bool copy_rows_make_surface(const TitleCopy& t) {
  const D3D12_RESOURCE_DESC& d = t.dst.desc;
  const auto& f = t.src.foot.Footprint;
  if (t.whole || !t.src.type || t.dst.type || !(uint32_t(d.Flags) & kGpuWrites & ~uint32_t(D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) || (uint32_t(d.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) ||
      d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || t.z || f.Depth > 1)
    return false;
  const bool all = copy_levels(d) == 1 && copy_layers(d) == 1 && !t.x && !t.y && (t.boxed ? t.box.right - t.box.left >= d.Width && t.box.bottom - t.box.top >= d.Height : f.Width >= d.Width && f.Height >= d.Height);
  return all || xg::texture_chain(d)->why;
}
uint32_t title_element_bytes(DXGI_FORMAT f);  // title_copy.inl
// What is copied, level by level: `ds` and `dd` as the title describes them, the levels the two images have.
std::vector<vkhost::compute::Batch::CopyPart> copy_parts(const TitleCopy& t, uint32_t src_levels, uint32_t dst_levels) {
  std::vector<vkhost::compute::Batch::CopyPart> parts;
  const D3D12_RESOURCE_DESC &s = t.src.desc, &d = t.dst.desc;
  const auto size = [](const D3D12_RESOURCE_DESC& of, uint32_t level) {
    return std::array<uint32_t, 3>{std::max(1u, uint32_t(of.Width) >> level), std::max(1u, of.Height >> level), of.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? std::max(1u, uint32_t(of.DepthOrArraySize) >> level) : 1u};
  };
  if (t.whole) {
    for (uint32_t l = 0; l < std::min({copy_levels(s), copy_levels(d), src_levels, dst_levels}); ++l) {
      const auto e = size(s, l);
      if (e != size(d, l)) break;
      parts.push_back({.src_level = l, .dst_level = l, .layers = std::min(copy_layers(s), copy_layers(d)), .w = e[0], .h = e[1], .d = e[2]});
    }
    return parts;
  }
  const uint32_t sl = t.src.subresource % copy_levels(s), dl = t.dst.subresource % copy_levels(d);
  vkhost::compute::Batch::CopyPart p{.src_level = sl, .src_layer = t.src.subresource / copy_levels(s) % copy_layers(s), .dst_level = dl, .dst_layer = t.dst.subresource / copy_levels(d) % copy_layers(d)};
  const auto e = size(s, sl), to = size(d, dl);
  if (sl >= src_levels || dl >= dst_levels || t.x >= to[0] || t.y >= to[1] || t.z >= to[2]) return parts;
  const D3D12_BOX b = t.boxed ? t.box : D3D12_BOX{0, 0, 0, e[0], e[1], e[2]};
  if (b.left >= b.right || b.top >= b.bottom || b.front >= b.back || b.right > e[0] || b.bottom > e[1] || b.back > e[2]) return parts;
  p.sx = int32_t(b.left), p.sy = int32_t(b.top), p.sz = int32_t(b.front), p.dx = int32_t(t.x), p.dy = int32_t(t.y), p.dz = int32_t(t.z);
  p.w = std::min(b.right - b.left, to[0] - t.x), p.h = std::min(b.bottom - b.top, to[1] - t.y), p.d = std::min(b.back - b.front, to[2] - t.z);
  parts.push_back(p);
  return parts;
}
bool copies_all_of(const TitleCopy& t, const std::vector<vkhost::compute::Batch::CopyPart>& parts, uint32_t levels) {  // the destination's whole surface, every level of it
  return t.whole ? parts.size() >= levels
                 : levels == 1 && copy_layers(t.dst.desc) == 1 && parts.size() == 1 && !parts[0].dx && !parts[0].dy && !parts[0].dz && parts[0].w == t.dst.desc.Width && parts[0].h == t.dst.desc.Height;
}
// 1: done here; 0: nothing of ours in it (both sides are title memory); -1: not done, `what` says why. The replay thread, in the list's order.
int copy_title_surfaces(const TitleCopy& t, std::string& what) {
  namespace vc = vkhost::compute;
  const bool to_memory = t.dst.type || title_block_format(t.dst.desc.Format);  // (such a copy goes among the dispatches, behind them as it is)
  for (const TitleCopySide* s : {&t.src, &t.dst})
    if (!to_memory && !s->type && replay::pending_compute_names(s->address)) replay::submit_compute();  // the dispatches before it are done with both
  std::lock_guard g(g_compose_lock);
  const CopyHostSide from = copy_host_side_locked(t.src);
  CopyHostSide to = copy_host_side_locked(t.dst);
  std::string err;
  if (!from && !to && copy_rows_make_surface(t))
    if (auto made = copy_surface_for(t.dst.desc, err)) {
      if (made->image.levels > 1) define_levels_locked(*made);
      if (made->image.image) to.colour = (g_compose[t.dst.address] = std::move(made)).get();
    }
  if (!from && to && title_block_format(t.dst.desc.Format)) no_surface_for_blocks_locked(to), to = CopyHostSide{};  // (blocks out of the title's memory go to its memory)
  if (!from && !to) return 0;
  if (!g_fast_batch) g_fast_batch = std::make_unique<vc::Batch>();
  err.clear();
  if (from.depth) {
    if (t.dst.type) return copy_depth_to_rows_locked(t, *from.depth, what);
    DepthTarget& s = *from.depth;
    const uint32_t w = s.image.image ? s.image.width : uint32_t(t.src.desc.Width), h = s.image.image ? s.image.height : t.src.desc.Height;
    if (!t.whole && (t.x || t.y || t.boxed || t.src.subresource % (copy_levels(t.src.desc) * copy_layers(t.src.desc)) || t.dst.subresource % (copy_levels(t.dst.desc) * copy_layers(t.dst.desc))))
      return copy_depth_part_locked(t, s, to, what);
    if (t.src.desc.Width != t.dst.desc.Width || t.src.desc.Height != t.dst.desc.Height) return copy_depth_part_locked(t, s, to, what);
    const bool half = s.image.image && vc::half_depth(s.image);
    if (to.colour) return copy_depth_to_colour_locked(t, s, *to.colour, what);
    depth_sized_locked(t.dst.address, w, h, true, half);
    auto& d = g_depth[t.dst.address];
    if (!d) d = std::make_unique<DepthTarget>();
    if (!(uint32_t(t.dst.desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) claim_copy_locked(t.dst.address, d->of_copy);  // programs look for it by this (bind_compute_images)
    if (s.clear_pending || !s.image.image) {  // it is empty until its next use: so is the copy
      d->clear_pending = true, d->clear_value = s.clear_value, d->stencil_clear_pending = s.stencil_clear_pending, d->stencil_value = s.stencil_value, depth_written(*d);
      return what = "depth: emptied like its source", 1;
    }
    if (d->image.image && (d->image.width != w || d->image.height != h || vc::half_depth(d->image) != half)) return what = "the depth surface there is of another shape", -1;
    if (!d->image.image) d->image = copied_depth_image_locked(w, h, half, err);
    if (!d->image.image) return what = "no depth surface: " + err, -1;
    const vc::Batch::CopyPart all{.w = w, .h = h};
    if (!g_fast_batch->copy_between(s.image, d->image, {&all, 1}, true, &err)) return what = "depth: " + err, -1;
    d->clear_pending = d->stencil_clear_pending = false, depth_written(*d);
    return what = "depth to depth", 1;
  }
  if (from.colour && title_block_format(t.dst.desc.Format)) return copy_surface_to_blocks_locked(t, *from.colour, to, what);
  if (to.depth) return what = "into a depth buffer from elsewhere", -1;
  if (from.colour) {
    ComposeTarget& s = *from.colour;
    if (t.dst.type) return copy_surface_to_rows_locked(t, s, what);
    if (!s.cleared) return what = "its source has no contents yet", 1;
    if (s.image.width != t.src.desc.Width || s.image.height != t.src.desc.Height) return copy_scaled_locked(t, s, to, what);
    if (!to.colour) {
      auto made = copy_surface_for(t.dst.desc, err);
      if (!made) return what = "no surface for its destination: " + err, -1;
      if (made->image.texel_bytes != s.image.texel_bytes) return what = "two sizes of texels", -1;
      if (made->image.levels > 1) define_levels_locked(*made);
      if (!made->image.image) return what = "no surface for its destination", -1;
      if (!(uint32_t(t.dst.desc.Flags) & kGpuWrites)) claim_copy_locked(t.dst.address, made->of_copy);
      to.colour = (g_compose[t.dst.address] = std::move(made)).get();
    }
    ComposeTarget& d = *to.colour;
    if (d.image.width != t.dst.desc.Width || d.image.height != t.dst.desc.Height) return copy_scaled_locked(t, s, to, what);
    const auto parts = copy_parts(t, s.image.levels, d.image.levels);
    if (parts.empty()) return what = "nothing of it lies inside both", -1;
    const bool all = copies_all_of(t, parts, d.image.levels) && d.image.depth == copy_layers(t.dst.desc);  // (a volume's slices are not looked at: it is emptied first)
    if (!d.cleared && !all) g_fast_batch->clear_image(d.image, d.clear_color.data(), &err, true);
    if (!g_fast_batch->copy_between(s.image, d.image, parts, all, &err)) return what = "surfaces: " + err, -1;
    d.cleared = true;
    return what = "surface to surface", 1;
  }
  // into a surface of ours, from the title's memory
  ComposeTarget& d = *to.colour;
  if (!t.src.type) return copy_texture_to_surface_locked(t, d, what);
  const auto& f = t.src.foot.Footprint;
  if (d.image.block != 1 || d.image.width != t.dst.desc.Width || d.image.height != t.dst.desc.Height) return what = "its destination is kept in another shape", -1;
  const D3D12_BOX b = t.boxed ? t.box : D3D12_BOX{0, 0, 0, f.Width, f.Height, std::max(1u, f.Depth)};
  const uint32_t levels = copy_levels(t.dst.desc), dl = t.dst.subresource % levels, layer = t.dst.subresource / levels % copy_layers(t.dst.desc), bytes = d.image.texel_bytes;
  const uint32_t w = std::max(1u, uint32_t(t.dst.desc.Width) >> dl), h = std::max(1u, t.dst.desc.Height >> dl);
  if (dl >= d.image.levels || b.left >= b.right || b.top >= b.bottom || b.front != 0 || b.back != 1 || b.right > f.Width || b.bottom > f.Height || t.x + (b.right - b.left) > w || t.y + (b.bottom - b.top) > h || t.z)
    return what = "rows that do not fit", -1;
  if (title_element_bytes(f.Format) != bytes) return what = "rows with texels of another size than the surface has here", -1;
  const uint32_t cw = b.right - b.left, ch = b.bottom - b.top;
  vc::Buffer staging = vc::make_buffer(size_t(cw) * bytes * ch);
  if (!staging.map) return what = "no staging memory", -1;
  for (uint32_t y = 0; y < ch; ++y)
    if (!copy_from_title(static_cast<uint8_t*>(staging.map) + size_t(cw) * bytes * y, reinterpret_cast<const void*>(uintptr_t(t.src.address + t.src.foot.Offset + uint64_t(f.RowPitch) * (b.top + y) + uint64_t(b.left) * bytes)), size_t(cw) * bytes))
      return what = "its rows cannot be read", -1;
  if (!d.cleared) g_fast_batch->clear_image(d.image, d.clear_color.data(), &err, true);
  const vc::Batch::CopyPart part{.dst_level = dl, .dst_layer = layer, .dx = int32_t(t.x), .dy = int32_t(t.y), .w = cw, .h = ch};
  if (!g_fast_batch->copy_rows(std::move(staging), cw, ch, d.image, part, &err)) return what = "rows: " + err, -1;
  d.cleared = true;
  return what = "rows into a surface", 1;
}
std::string copy_side_text(const TitleCopySide& s, bool whole) {
  const D3D12_RESOURCE_DESC& d = s.desc;
  std::string t = std::format("0x{:x}", s.address);
  if (s.type) return t + std::format("+0x{:x} rows of {}x{}x{} DXGI {} pitch {}", s.foot.Offset, s.foot.Footprint.Width, s.foot.Footprint.Height, s.foot.Footprint.Depth, int(s.foot.Footprint.Format), s.foot.Footprint.RowPitch);
  if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return t + std::format(" buffer of {}", d.Width);
  t += std::format(" {}x{}x{} DXGI {} levels {} layout {} flags 0x{:x}", d.Width, d.Height, d.DepthOrArraySize, int(d.Format), d.MipLevels, int(d.Layout), uint32_t(d.Flags));
  return whole ? t : t + std::format(" [{}]", s.subresource);
}
bool copy_title_texture(const TitleCopy& c, std::string& what);  // title_copy.inl: both sides in the title's memory
void replay_title_copy(const ListRecord& r, const Command& c) {
  static const bool on = [] { const char* v = GDK_ENV("GDK_TITLE_COPIES"); return !(v && *v == '0'); }();
  static struct { uint64_t calls = 0, done = 0; std::map<std::string, uint64_t> by; std::set<std::array<uint64_t, 4>> told; } n;  // (one thread replays)
  TitleCopy t{};
  std::string what;
  bool done = false;
  if (c.pool == UINT32_MAX || uint64_t(c.pool) + sizeof t > r.pool.size()) what = "not what these calls were taken for";
  else {
    std::memcpy(&t, r.pool.data() + c.pool, sizeof t);
    if (!on) what = "switched off";
    else if (const int k = copy_title_surfaces(t, what)) {
      done = k > 0;
      if (done && !t.dst.type && !title_block_format(t.dst.desc.Format)) image_written(t.dst.address | uint64_t(t.whole ? 0u : t.dst.subresource % copy_levels(t.dst.desc)) << 8, 0, t.whole, true);  // (images_back.h)
    }
    else if (t.whole && t.src.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {  // two buffers
      const uint64_t bytes = std::min(t.src.desc.Width, t.dst.desc.Width);
      done = t.dst.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && (replay::queue_title_copy(t.dst.address, t.src.address, bytes) || (replay::flush_compute(), copy_title_range(t.dst.address, t.src.address, bytes)));
      what = "buffer to buffer";
    } else done = copy_title_texture(t, what);
  }
  ++n.calls, n.done += done;
  ++n.by[(done ? "" : "NOT DONE, ") + what];
  if (t.dst.address && n.told.size() < 600 && n.told.insert({t.dst.address, t.src.address, uint64_t(t.dst.subresource) << 32 | t.src.subresource, t.src.type}).second)
    log::info("d3d12x: title copy {}: {} at {},{},{} <- {}{}, flags {}: {}{}", c.slot, copy_side_text(t.dst, t.whole), t.x, t.y, t.z, copy_side_text(t.src, t.whole),
              t.boxed ? std::format(" box {},{},{} to {},{},{}", t.box.left, t.box.top, t.box.front, t.box.right, t.box.bottom, t.box.back) : std::string(), t.flags, done ? "" : "NOT DONE, ", what);
  if (n.calls <= 4 || !(n.calls & (n.calls - 1))) {
    std::string all;
    for (const auto& [k, v] : n.by) all += std::format("; {} {}", v, k);
    log::info("d3d12x: the title's texture copies: {}, {} done{}", n.calls, n.done, all);
  }
}
