// title_copy_blocks.inl (2026-12-26): list slots 85 and 86 from a surface of whole numbers (R32G32_UINT, R16G16B16A16_UINT, R32G32B32A32_UINT) into a block-compressed texture: a texel is a
// block. The blocks go into the title's memory (title_blocks.inl), not into an image of ours: every T# on such a texture has an image of its own (its first level, how many, sRGB or not), most of them made
// later than the copy, and all of them are made from there. So levels, layers, a second copy beside the first, a texture that leaves the cache and comes back, and whatever the title puts there
// later need nothing more. Included by d3d12x.cpp behind title_copy_more.inl. The replay thread, g_compose_lock held.
struct BlocksOnWay { uint64_t lo, hi, mark; };
std::vector<BlocksOnWay> g_blocks_on_way;  // (g_compose_lock)
// Once a present. Who reads the texture's memory waits for the blocks, but not a dispatch that is being put together: it holds the lock the wait would take, and gets what was there before. When they have
// arrived, the textures are taken up once more.
void title_blocks_arrived_locked() {
  std::erase_if(g_blocks_on_way, [](const BlocksOnWay& b) {
    if (!replay::image_over(b.mark)) return false;
    title_textures_rewritten_locked(b.lo, b.hi);
    return true;
  });
}
// No image of ours can be a block-compressed texture: one that is found at the address of such a copy's destination is of a resource that lay there before. It has nothing to say any more, for readers look
// for it before they look at the title's textures.
void no_surface_for_blocks_locked(const CopyHostSide& to) {
  if (to.colour) to.colour->cleared = false;
  if (to.depth && to.depth->image.image) to.depth->clear_pending = false, g_depth_old.emplace_back(vkhost::present::presented(), std::move(to.depth->image)), to.depth->image = {}, ++to.depth->park.parks;
}
// One level of one layer, or a box of it, to a place in one subresource (`x`, `y` in its texels).
bool copy_blocks_locked(const TitleCopySide& to, uint64_t surface, const vkhost::compute::Image& im, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, const D3D12_BOX* box, std::string& what) {
  TitlePlane d;
  if (!title_plane(to, d, what)) return what = "blocks into a texture: " + what, false;
  if (!d.rows || d.depth > 1 || im.kind == 1 || im.block != 1 || im.depth_aspect || d.bytes != im.texel_bytes)
    return what = std::format("blocks into a texture: texels of {} bytes into blocks of {}", im.texel_bytes, d.bytes), false;
  if (level >= im.levels || layer >= im.depth) return what = "blocks into a texture: a level or layer their surface has not", false;
  uint32_t sx = 0, sy = 0, w = std::max(1u, im.width >> level), h = std::max(1u, im.height >> level);
  if (box) {
    if (box->right <= box->left || box->bottom <= box->top || box->right > w || box->bottom > h) return what = "blocks into a texture: a box beyond their surface", false;
    sx = box->left, sy = box->top, w = box->right - sx, h = box->bottom - sy;
  }
  const uint32_t dx = x / d.block, dy = y / d.block;
  uint64_t at = 0;
  if (dx >= d.width || dy >= d.height || !title_slice(to, d, 0, at)) return what = "blocks into a texture: a place outside it", false;
  replay::TitleBlocks b;
  b.surface = surface, b.image = &im, b.level = level, b.layer = layer, b.x = sx, b.y = sy, b.w = std::min(w, d.width - dx), b.h = std::min(h, d.height - dy);
  b.base = d.base + at, b.rows = d.rows + dy, b.columns = d.columns + dx, b.bytes = d.bytes;
  std::string why;
  if (!replay::queue_title_blocks(b, why)) return what = "blocks into a texture: " + why, false;
  return true;
}
int copy_surface_to_blocks_locked(const TitleCopy& t, ComposeTarget& s, const CopyHostSide& to, std::string& what) {
  const D3D12_RESOURCE_DESC &sd = t.src.desc, &dd = t.dst.desc;
  if (!s.cleared) return what = "its source has no contents yet", 1;
  if (s.image.width != sd.Width || s.image.height != sd.Height) return what = "blocks into a texture: their surface is kept smaller than it is", -1;
  if (g_fast_batch && (g_fast_batch->draws() || g_fast_batch->copies() || g_fast_batch->counts())) {  // what is drawn so far goes to the queue first
    if (async_submit_on()) g_flush_why.now = FlushWhy::dispatch, flush_fast_batch_async_locked();
    else flush_fast_batch_locked();
  }
  const uint32_t sl = copy_levels(sd), dl = copy_levels(dd);
  bool done = true, any = false;
  if (!t.whole) done = any = copy_blocks_locked(t.dst, t.src.address, s.image, t.src.subresource % sl, t.src.subresource / sl % copy_layers(sd), t.x, t.y, t.boxed ? &t.box : nullptr, what);
  else
    for (uint32_t layer = 0; done && layer < std::min(copy_layers(sd), copy_layers(dd)); ++layer)
      for (uint32_t level = 0; done && level < std::min({sl, dl, s.image.levels}); ++level) {
        TitleCopySide side = t.dst;
        side.type = 0, side.subresource = layer * dl + level;
        done = copy_blocks_locked(side, t.src.address, s.image, level, layer, 0, 0, nullptr, what), any |= done;
      }
  if (any) {
    no_surface_for_blocks_locked(to);
    xg::TextureLayoutInfo li{};
    const char* why = nullptr;
    const uint64_t lo = t.dst.address, hi = lo + (xg::texture_layout_info(dd, li, &why) ? std::max<uint64_t>(1, li.size) : 1);
    title_textures_rewritten_locked(lo, hi);
    const auto known = std::find_if(g_blocks_on_way.begin(), g_blocks_on_way.end(), [&](const BlocksOnWay& b) { return b.lo == lo && b.hi == hi; });
    if (known != g_blocks_on_way.end()) known->mark = replay::image_mark();  // (level after level of one texture)
    else g_blocks_on_way.push_back({lo, hi, replay::image_mark()});
  }
  if (!done) return -1;
  return what = "blocks into a texture", 1;
}
