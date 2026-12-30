// title_copy_more.inl (2026-12-26): the title's texture copies (list slots 85 and 86) that take more than a copy between two images of ours: a depth buffer into a colour surface, a part of
// one into another, a surface into rows of a buffer, a texture out of the title's memory into a surface, surfaces that are kept smaller than the title's. title_copy_host.inl finds the sides and
// calls these; included by d3d12x.cpp behind title_copy.inl, whose planes are used here. All of it on the replay thread, at the copy's place in its list, g_compose_lock held.
// 1: done; -1: not done, and `what` says why (kinds, never addresses: the caller counts by it).
struct CopyBox { uint32_t x = 0, y = 0, z = 0, w = 0, h = 0, d = 0; };
// What of a side of w x h x d texels is copied. False: an empty box, or one that reaches beyond it.
bool copy_box(const TitleCopy& t, uint32_t w, uint32_t h, uint32_t d, CopyBox& b) {
  b = {0, 0, 0, w, h, d};
  if (!t.boxed) return true;
  if (t.box.left >= t.box.right || t.box.top >= t.box.bottom || t.box.front >= t.box.back || t.box.right > w || t.box.bottom > h || t.box.back > d) return false;
  b = {t.box.left, t.box.top, t.box.front, t.box.right - t.box.left, t.box.bottom - t.box.top, t.box.back - t.box.front};
  return true;
}
vkhost::compute::Buffer copy_room_locked(uint64_t bytes) {  // memory for a copy's way, the batch's until it is over
  return draw_arena_on() ? arena_slice_locked(bytes) : vkhost::compute::make_buffer(bytes);
}
// Every slice of a depth array is a depth buffer of its own, as many bytes behind the one before as a slice has: where the one that a subresource names lies. False: a smaller level, or not known.
bool copy_depth_place(const TitleCopySide& s, uint64_t& at) {
  const uint32_t levels = copy_levels(s.desc), slice = s.subresource / levels % copy_layers(s.desc);
  at = s.address;
  if (s.subresource % levels) return false;
  if (!slice) return true;
  xg::TextureLayoutInfo li{};
  const char* why = nullptr;
  return xg::texture_layout_info(s.desc, li, &why) && (at += slice * (li.size / s.desc.DepthOrArraySize), true);
}
DepthTarget* copy_depth_slice_locked(const TitleCopySide& s, DepthTarget* first) {
  uint64_t at = 0;
  if (!copy_depth_place(s, at)) return nullptr;
  if (at == s.address) return first;
  const uint32_t k = std::max(1u, depth_reduction(s.desc.Width, s.desc.Height));
  depth_sized_locked(at, uint32_t(s.desc.Width) / k, s.desc.Height / k, false);
  const auto d = g_depth.find(at);
  return d != g_depth.end() ? d->second.get() : nullptr;
}
// An image for a depth buffer that something is copied into, in every size that a draw gets one (execute_draw_fast): without these a map of 640 x 2560 or 1536 x 1536 is refused.
vkhost::compute::Image copied_depth_image_locked(uint32_t w, uint32_t h, bool half, std::string& err) {
  const bool shadow = vkhost::shadow_allowance_extent(w, h);
  vkhost::ScopedShadowAllowance scoped_shadow(shadow);
  vkhost::ScopedInternalPixelBudget scoped_budget(vkhost::internal_pixel_budget_allowed(w, h));
  auto im = vkhost::compute::make_depth_image(w, h, &err, half);
  if (shadow && im.image) shadow_allowance_charge_locked(im, "depth, for a copy");
  return im;
}
// A depth buffer, or a part of it, into a colour surface that is there: its bits go through memory, for no copy goes from one aspect to another.
int copy_depth_to_colour_locked(const TitleCopy& t, DepthTarget& s, ComposeTarget& d, std::string& what) {
  namespace vc = vkhost::compute;
  const D3D12_RESOURCE_DESC &sd = t.src.desc, &dd = t.dst.desc;
  const bool there = s.image.image != VK_NULL_HANDLE, stencil = !t.whole && t.src.subresource >= copy_levels(sd) * copy_layers(sd);
  if (stencil && there && vc::half_depth(s.image)) return what = "a stencil that its depth buffer has not", -1;
  const uint32_t bytes = stencil ? 1u : !there ? d.image.texel_bytes : vc::half_depth(s.image) ? 2u : 4u;
  if (d.image.block != 1 || d.image.texel_bytes != bytes || (bytes != 1 && bytes != 2 && bytes != 4))
    return what = std::format("a depth buffer of {} bytes a texel into a colour surface of {}", bytes, d.image.texel_bytes), -1;
  if ((there && (s.image.width != sd.Width || s.image.height != sd.Height)) || d.image.width != dd.Width || d.image.height != dd.Height) return what = "a depth buffer into a colour surface, one of them kept smaller than it is", -1;
  const uint32_t levels = copy_levels(dd), level = t.whole ? 0 : t.dst.subresource % levels, layer = t.whole ? 0 : t.dst.subresource / levels % copy_layers(dd);
  const uint32_t w = std::max(1u, d.image.width >> level), h = std::max(1u, d.image.height >> level);
  CopyBox b;
  if (!copy_box(t, uint32_t(sd.Width), sd.Height, 1, b) || level >= d.image.levels || layer >= d.image.depth || t.x >= w || t.y >= h || t.z) return what = "a part of a depth buffer that lies outside", -1;
  const vc::Batch::CopyPart part{.dst_level = level, .dst_layer = layer, .sx = int32_t(b.x), .sy = int32_t(b.y), .dx = int32_t(t.x), .dy = int32_t(t.y), .w = std::min(b.w, w - t.x), .h = std::min(b.h, h - t.y)};
  const bool all = d.image.levels == 1 && d.image.depth == 1 && part.w == w && part.h == h;
  std::string err;
  const size_t texels = size_t(part.w) * part.h;
  vc::Buffer way = copy_room_locked(texels * bytes);
  if (!way.map) return what = "no memory for a depth buffer's way", -1;
  if (const bool empty = !there || (stencil ? s.stencil_clear_pending : s.clear_pending)) {  // it was only emptied: one value everywhere
    if (!d.cleared) g_fast_batch->clear_image(d.image, d.clear_color.data(), &err, true);
    if (bytes == 4) std::fill_n(static_cast<float*>(way.map), texels, s.clear_value);
    else if (bytes == 2) std::fill_n(static_cast<uint16_t*>(way.map), texels, uint16_t(std::lround(std::clamp(s.clear_value, 0.0f, 1.0f) * 65535.0f)));
    else std::memset(way.map, stencil ? int(s.stencil_value & 0xFF) : 0, texels);
    if (!g_fast_batch->copy_rows(std::move(way), part.w, part.h, d.image, part, &err)) return what = "depth to colour: " + err, -1;
  } else {
    if (!d.cleared && !all) g_fast_batch->clear_image(d.image, d.clear_color.data(), &err, true);
    if (!g_fast_batch->copy_depth(s.image, stencil, d.image, part, all, std::move(way), &err)) return what = "depth to colour: " + err, -1;
  }
  d.cleared = true;
  return what = stencil ? "a stencil into a colour surface" : "a depth buffer into a colour surface", 1;
}
// A part of a depth buffer, or a slice of a depth array, into another one; into a colour surface if that is what is there.
int copy_depth_part_locked(const TitleCopy& t, DepthTarget& first, const CopyHostSide& to, std::string& what) {
  namespace vc = vkhost::compute;
  const D3D12_RESOURCE_DESC &sd = t.src.desc, &dd = t.dst.desc;
  uint64_t da = 0;
  DepthTarget* const s = copy_depth_slice_locked(t.src, &first);
  if (!s) return what = "a level or a slice of a depth buffer that is not there", -1;
  if (uint64_t from = 0; seeview::on() && copy_depth_place(t.src, from)) in_view::kept_on(from);  // (2026-12-30, seeview.inl) what it holds lives on in the copy
  if (to.colour) return copy_depth_to_colour_locked(t, *s, *to.colour, what);
  const uint32_t k = std::max(1u, depth_reduction(sd.Width, sd.Height)), kd = std::max(1u, depth_reduction(dd.Width, dd.Height)), w = uint32_t(dd.Width) / kd, h = dd.Height / kd;
  CopyBox b;
  if (!copy_depth_place(t.dst, da) || !copy_box(t, uint32_t(sd.Width), sd.Height, 1, b) || t.x >= dd.Width || t.y >= dd.Height || t.z) return what = "a part of a depth buffer that lies outside", -1;
  b.w = std::min<uint32_t>(b.w, uint32_t(dd.Width) - t.x), b.h = std::min(b.h, dd.Height - t.y);
  if (k != kd || (b.x | b.y | b.w | b.h | t.x | t.y) % k) return what = "a part of a depth buffer that is kept smaller than it is", -1;
  const vc::Batch::CopyPart part{.sx = int32_t(b.x / k), .sy = int32_t(b.y / k), .dx = int32_t(t.x / k), .dy = int32_t(t.y / k), .w = b.w / k, .h = b.h / k};
  const bool all = part.w == w && part.h == h, there = s->image.image != VK_NULL_HANDLE;
  if (!all && (!there || s->clear_pending)) return what = "a part of a depth buffer that was only emptied", -1;
  const bool half = there && vc::half_depth(s->image);
  depth_sized_locked(da, w, h, true, half);
  auto& d = g_depth[da];
  if (!d) d = std::make_unique<DepthTarget>();
  if (!(uint32_t(dd.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) claim_copy_locked(da, d->of_copy);
  if (!there || s->clear_pending) {  // (all of it) it is empty until its next use: so is the copy
    d->clear_pending = true, d->clear_value = s->clear_value, d->stencil_clear_pending = s->stencil_clear_pending, d->stencil_value = s->stencil_value, depth_written(*d);
    return what = "depth: emptied like its source", 1;
  }
  if (d->image.image && (d->image.width != w || d->image.height != h || vc::half_depth(d->image) != half)) return what = "the depth surface there is of another shape", -1;
  std::string err;
  if (!d->image.image) {
    d->image = copied_depth_image_locked(w, h, half, err);
    if (!d->image.image) return what = "no depth surface: " + err, -1;
    if (!d->clear_pending) d->clear_pending = true, d->clear_value = 0.0f;  // (what no draw and no copy has written)
    if (!half && !d->stencil_clear_pending) d->stencil_clear_pending = true, d->stencil_value = 0;
  }
  if (!all && d->clear_pending) {  // what lies around the part is emptied now
    if (!g_fast_batch->depth_layer(nullptr, d->image, 0, half || d->stencil_clear_pending, d->clear_value, &err)) return what = "depth: " + err, -1;
    d->clear_pending = false;
  }
  if (!g_fast_batch->copy_between(s->image, d->image, {&part, 1}, all, &err)) return what = "depth: " + err, -1;
  if (all) d->clear_pending = d->stencil_clear_pending = false;
  depth_written(*d);
  return what = "a part of a depth buffer, or a slice, into another", 1;
}
// ---- into rows of a buffer: the title's readbacks -------------------------------------------------
// A level and layer of an image, or a box of it, into rows of a buffer in the title's memory. It goes among the dispatches, behind the draws so far: the title's fence comes behind both, and whoever
// reads the rows here waits for them (replay::queue_title_rows). `surface`: its address, by which a later draw into it knows that it comes behind. `empty`, `empty_stencil`: a depth buffer's clears
// that no draw has carried out yet.
int copy_image_to_rows_locked(const TitleCopy& t, uint64_t surface, const vkhost::compute::Image& im, bool stencil, const float* empty, const uint32_t* empty_stencil, std::string& what) {
  namespace vc = vkhost::compute;
  const D3D12_RESOURCE_DESC& s = t.src.desc;
  const auto& f = t.dst.foot.Footprint;
  const uint32_t levels = copy_levels(s), level = t.src.subresource % levels, layer = im.depth_aspect ? 0 : t.src.subresource / levels % copy_layers(s);
  const uint32_t bytes = !im.depth_aspect ? im.texel_bytes : stencil ? 1u : vc::half_depth(im) ? 2u : 4u, of = title_element_bytes(f.Format);
  if (im.width != s.Width || im.height != s.Height || level >= im.levels) return what = "into rows: a surface that is kept smaller than it is", -1;
  if (im.block != 1 || !bytes || of != bytes || f.RowPitch % bytes) return what = std::format("into rows: texels of {} bytes into elements of {}", bytes, of), -1;
  CopyBox b;
  if (!copy_box(t, std::max(1u, im.width >> level), std::max(1u, im.height >> level), im.kind == 1 ? std::max(1u, im.depth >> level) : 1u, b)) return what = "into rows: a box beyond its source", -1;
  const uint64_t depth = std::max(1u, f.Depth), first = t.dst.foot.Offset + (uint64_t(t.z) * f.Height + t.y) * f.RowPitch + uint64_t(t.x) * bytes;
  if (uint64_t(t.x) + b.w > f.Width || uint64_t(t.y) + b.h > f.Height || uint64_t(t.z) + b.d > depth ||
      first + (uint64_t(b.d - 1) * f.Height + b.h - 1) * f.RowPitch + uint64_t(b.w) * bytes > t.dst.desc.Width)
    return what = "into rows: more than their place", -1;
  if (g_fast_batch && (g_fast_batch->draws() || g_fast_batch->copies() || g_fast_batch->counts())) {  // what is drawn so far goes to the queue first
    if (async_submit_on()) g_flush_why.now = FlushWhy::dispatch, flush_fast_batch_async_locked();
    else flush_fast_batch_locked();
  }
  replay::TitleRows r;
  r.surface = surface, r.image = &im, r.stencil = stencil, r.level = level, r.layer = layer, r.x = b.x, r.y = b.y, r.z = b.z, r.w = b.w, r.h = b.h, r.d = b.d;
  r.address = t.dst.address + first, r.bytes = bytes, r.row = f.RowPitch / bytes, r.rows = f.Height, r.empty = empty, r.empty_stencil = empty_stencil;
  std::string why;
  if (!replay::queue_title_rows(r, why)) return what = "into rows: " + why, -1;
  return what = im.depth_aspect ? "a depth buffer into rows" : "a surface into rows", 1;
}
int copy_depth_to_rows_locked(const TitleCopy& t, DepthTarget& first, std::string& what) {
  uint64_t at = t.src.address;
  copy_depth_place(t.src, at);
  DepthTarget* const s = copy_depth_slice_locked(t.src, &first);
  if (!s || !s->image.image) return what = "into rows: a depth buffer nobody drew into", -1;
  if (uint64_t from = 0; seeview::on() && copy_depth_place(t.src, from)) in_view::kept_on(from);
  const bool half = vkhost::compute::half_depth(s->image), stencil = t.src.subresource >= copy_levels(t.src.desc) * copy_layers(t.src.desc);
  if (stencil && half) return what = "a stencil that its depth buffer has not", -1;
  const int done = copy_image_to_rows_locked(t, at, s->image, stencil, s->clear_pending ? &s->clear_value : nullptr, s->stencil_clear_pending && !half ? &s->stencil_value : nullptr, what);
  if (done > 0 && (s->clear_pending || s->stencil_clear_pending)) s->clear_pending = s->stencil_clear_pending = false, replay::submit_compute();  // (carried out ahead of it; draws that only test against it, too)
  return done;
}
int copy_surface_to_rows_locked(const TitleCopy& t, ComposeTarget& s, std::string& what) {
  if (!s.cleared) return what = "its source has no contents yet", 1;
  return copy_image_to_rows_locked(t, t.src.address, s.image, false, nullptr, nullptr, what);
}
// ---- a texture in the title's memory into a surface -------------------------------------------------
// One subresource, or a box of it: its elements are put in rows first, whatever lay-out it has. A block of 4 x 4 texels counts as one element, and goes into one texel of its size.
bool copy_texture_plane_locked(const TitleCopySide& from, ComposeTarget& d, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t z, const D3D12_BOX* box, std::string& what) {
  namespace vc = vkhost::compute;
  TitlePlane s;
  if (!title_plane(from, s, what)) return what = "a texture into a surface: " + what, false;
  if (s.bytes != d.image.texel_bytes || d.image.block != 1) return what = std::format("a texture into a surface: elements of {} bytes into texels of {}", s.bytes, d.image.texel_bytes), false;
  uint32_t sx = 0, sy = 0, sz = 0, w = s.width, h = s.height, n = s.depth;
  if (box) {
    if (box->right <= box->left || box->bottom <= box->top || box->back <= box->front) return what = "a texture into a surface: an empty box", false;
    sx = box->left / s.block, sy = box->top / s.block, sz = box->front;
    const uint32_t ex = (box->right + s.block - 1) / s.block, ey = (box->bottom + s.block - 1) / s.block;
    if (ex > s.width || ey > s.height || box->back > s.depth) return what = "a texture into a surface: a box beyond its source", false;
    w = ex - sx, h = ey - sy, n = box->back - sz;
  }
  const uint32_t dw = std::max(1u, d.image.width >> level), dh = std::max(1u, d.image.height >> level), dd = d.image.kind == 1 ? std::max(1u, d.image.depth >> level) : 1u;
  if (level >= d.image.levels || x >= dw || y >= dh || z >= dd) return what = "a texture into a surface: a place outside it", false;
  w = std::min(w, dw - x), h = std::min(h, dh - y), n = std::min(n, dd - z);
  // what still writes there goes first
  uint64_t begin = 0, end = 0;
  if (!title_slice(from, s, sz, begin) || !title_slice(from, s, sz + n - 1, end)) return what = "a texture into a surface: no such slice", false;
  uint64_t lo = uint64_t(sy) * s.pitch + uint64_t(sx) * s.bytes, hi = uint64_t(sy + h - 1) * s.pitch + uint64_t(sx + w) * s.bytes;
  if (s.rows) {
    const auto r = std::minmax_element(s.rows + sy, s.rows + sy + h), c = std::minmax_element(s.columns + sx, s.columns + sx + w);
    lo = uint64_t(*r.first) + *c.first, hi = uint64_t(*r.second) + *c.second + s.bytes;
  }
  lo += s.base + std::min(begin, end), hi += s.base + std::max(begin, end);
  if (hi <= lo || hi >> 40) return what = "a texture into a surface: no place in title memory", false;
  replay::sync_compute_for_read(lo, hi - lo);
  const size_t line = size_t(w) * s.bytes;
  vc::Buffer staging = copy_room_locked(line * h * n);
  if (!staging.map) return what = "no staging memory", false;
  for (uint32_t k = 0; k < n; ++k) {
    uint64_t at = 0;
    if (!title_slice(from, s, sz + k, at)) return what = "a texture into a surface: no such slice", false;
    for (uint32_t r = 0; r < h; ++r) {
      const uint64_t row = s.base + at + (s.rows ? uint64_t(s.rows[sy + r]) : uint64_t(sy + r) * s.pitch);
      if (!title_row_out(static_cast<uint8_t*>(staging.map) + (size_t(k) * h + r) * line, reinterpret_cast<const uint8_t*>(row), s.columns, sx, w, s.bytes)) return what = "a texture into a surface: it cannot be read", false;
    }
  }
  std::string err;
  if (!d.cleared) g_fast_batch->clear_image(d.image, d.clear_color.data(), &err, true);
  const vc::Batch::CopyPart part{.dst_level = level, .dst_layer = layer, .dx = int32_t(x), .dy = int32_t(y), .dz = int32_t(z), .w = w, .h = h, .d = n};
  if (!g_fast_batch->copy_rows(std::move(staging), w, h, d.image, part, &err)) return what = "a texture into a surface: " + err, false;
  d.cleared = true;
  return true;
}
int copy_texture_to_surface_locked(const TitleCopy& t, ComposeTarget& d, std::string& what) {
  const D3D12_RESOURCE_DESC &sd = t.src.desc, &dd = t.dst.desc;
  if (d.image.width != dd.Width || d.image.height != dd.Height) return what = "a texture into a surface that is kept smaller than it is", -1;
  const uint32_t sl = copy_levels(sd), dl = copy_levels(dd);
  if (!t.whole) {
    if (!copy_texture_plane_locked(t.src, d, t.dst.subresource % dl, t.dst.subresource / dl % copy_layers(dd), t.x, t.y, t.z, t.boxed ? &t.box : nullptr, what)) return -1;
    return what = "a texture into a surface", 1;
  }
  if (sd.Width != dd.Width || sd.Height != dd.Height) return what = "a texture into a surface of another size", -1;
  for (uint32_t layer = 0; layer < std::min(copy_layers(sd), copy_layers(dd)); ++layer)
    for (uint32_t level = 0; level < std::min({sl, dl, d.image.levels}); ++level) {
      TitleCopySide from = t.src;
      from.type = 0, from.subresource = layer * sl + level;
      if (!copy_texture_plane_locked(from, d, level, layer, 0, 0, 0, nullptr, what)) return -1;
    }
  return what = "a whole texture into a surface", 1;
}
// ---- surfaces that are kept smaller than the title's -------------------------------------------------
// The title's places are scaled to the sizes the two images have. Where a part comes to the same size on both sides its texels are copied, else it is scaled.
int copy_scaled_locked(const TitleCopy& t, ComposeTarget& s, const CopyHostSide& to, std::string& what) {
  namespace vc = vkhost::compute;
  const D3D12_RESOURCE_DESC &sd = t.src.desc, &dd = t.dst.desc;
  std::string err;
  ComposeTarget* d = to.colour;
  if (!d) {  // one for its destination, at the size that such a surface is kept at
    if (dd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || copy_layers(dd) > 1) return what = "kept smaller: no surface for its destination", -1;
    auto made = std::make_unique<ComposeTarget>();
    made->image = make_title_host_target(uint32_t(dd.Width), dd.Height, err, s.image.srgb_view != VK_NULL_HANDLE, dd.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, s.image.texel_bytes == 1 && s.extra_format == VK_FORMAT_UNDEFINED, s.extra_format, s.extra_format == VK_FORMAT_UNDEFINED ? 0 : s.image.texel_bytes, surface_levels(dd));
    if (!made->image.image) return what = "kept smaller: no surface for its destination: " + err, -1;
    made->extra_format = s.extra_format, made->alpha_one = s.alpha_one, made->bgr_order = s.bgr_order;
    if (made->image.levels > 1) define_levels_locked(*made);
    if (!made->image.image) return what = "kept smaller: no surface for its destination", -1;
    if (!(uint32_t(dd.Flags) & kGpuWrites)) claim_copy_locked(t.dst.address, made->of_copy);
    d = (g_compose[t.dst.address] = std::move(made)).get();
  }
  const auto parts = copy_parts(t, s.image.levels, d->image.levels);
  if (parts.empty() || s.image.kind == 1 || d->image.kind == 1) return what = "kept smaller: nothing of it lies inside both", -1;
  std::vector<vc::Batch::CopyPart> alike;
  std::vector<vc::Batch::ScaledPart> scaled;
  for (const auto& p : parts) {
    const auto edge = [](uint32_t at, uint32_t of, uint32_t level, uint32_t title) { return int32_t((uint64_t(at) * std::max(1u, of >> level) * 2 + std::max(1u, title >> level)) / (2ull * std::max(1u, title >> level))); };  // rounded
    vc::Batch::ScaledPart q{.src_level = p.src_level, .src_layer = p.src_layer, .dst_level = p.dst_level, .dst_layer = p.dst_layer, .layers = p.layers};
    const uint32_t x = uint32_t(p.sx), y = uint32_t(p.sy), dx = uint32_t(p.dx), dy = uint32_t(p.dy), SW = uint32_t(sd.Width), DW = uint32_t(dd.Width);
    q.from = {edge(x, s.image.width, p.src_level, SW), edge(y, s.image.height, p.src_level, sd.Height), edge(x + p.w, s.image.width, p.src_level, SW), edge(y + p.h, s.image.height, p.src_level, sd.Height)};
    q.to = {edge(dx, d->image.width, p.dst_level, DW), edge(dy, d->image.height, p.dst_level, dd.Height), edge(dx + p.w, d->image.width, p.dst_level, DW), edge(dy + p.h, d->image.height, p.dst_level, dd.Height)};
    if (q.from[2] <= q.from[0] || q.from[3] <= q.from[1] || q.to[2] <= q.to[0] || q.to[3] <= q.to[1]) continue;  // (less than half a texel here)
    const uint32_t w = uint32_t(q.from[2] - q.from[0]), h = uint32_t(q.from[3] - q.from[1]);
    if (w == uint32_t(q.to[2] - q.to[0]) && h == uint32_t(q.to[3] - q.to[1]))
      alike.push_back({.src_level = p.src_level, .src_layer = p.src_layer, .dst_level = p.dst_level, .dst_layer = p.dst_layer, .layers = p.layers, .sx = q.from[0], .sy = q.from[1], .dx = q.to[0], .dy = q.to[1], .w = w, .h = h});
    else scaled.push_back(q);
  }
  const bool all = copies_all_of(t, parts, d->image.levels) && d->image.depth == copy_layers(dd) && (alike.empty() || scaled.empty());
  if (!d->cleared && !all) g_fast_batch->clear_image(d->image, d->clear_color.data(), &err, true);
  if (!alike.empty() && !g_fast_batch->copy_between(s.image, d->image, alike, all, &err)) return what = "kept smaller: " + err, -1;
  if (!scaled.empty() && !g_fast_batch->scale_between(s.image, d->image, scaled, all, &err)) return what = "kept smaller: " + err, -1;
  d->cleared = true;
  return what = scaled.empty() ? "surface to surface, both kept smaller" : "surface to surface, scaled", 1;
}
