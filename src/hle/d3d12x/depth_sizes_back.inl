// depth_sizes_back.inl (30 December 2026), the hole that opened half a second before the page fault of 19:26:01. The lamps' pool at 0xa01820000 is 768 x 768 for one lamp and another size for the next. The
// title only EMPTIED it at the other size: then the address stands for a record without an image (its clear waits), and depth_sized_locked, asked for 768 x 768 again, went home before it looked among the sizes kept. The
// program that reads it had a second 768 x 768 image made ("made for a program that reads it, cleared to 1": 19:26:00.951, 01.221, 01.410, once a picture, and only 3 times in the 70 minutes before), and at the next change
// `old = {}` destroyed the kept one on the spot, record and all: under the chip's hands, and under those of the rows and lists kept from before, which know a map by the address of its record and the handle of its image. Both
// come again when the next ones are made: a list with the view of the destroyed image then counts as one that still stands. Included by d3d12x.cpp before depth_sized_locked; under g_compose_lock.
std::vector<std::unique_ptr<DepthTarget>> g_depth_records_gone;    // never freed: rows point at them (SeenRow::depth, ImagesKept::Target::of)
std::vector<std::unique_ptr<ComposeTarget>> g_stand_ins_gone;
std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> g_depth_meant;  // the size a record without an image at this address was made for
void bury_depth_image_locked(vkhost::compute::Image& im) {
  if (!im.image) return;
  if (vkhost::shadow_allowance_extent(im.width, im.height)) g_shadow_allowance_used -= std::min(g_shadow_allowance_used, im.alloc_bytes ? im.alloc_bytes : uint64_t(im.bytes()));
  g_depth_old.emplace_back(vkhost::present::presented(), std::move(im)), im = {};
}
void bury_depth_locked(std::unique_ptr<DepthTarget> d) {
  if (!d) return;
  bury_depth_image_locked(d->image), bury_depth_image_locked(d->store[0]), bury_depth_image_locked(d->store[1]);
  d->store_defined[0] = d->store_defined[1] = d->clear_pending = d->stencil_clear_pending = false, ++d->park.parks;
  g_depth_records_gone.push_back(std::move(d));
}
void bury_stand_in_locked(std::unique_ptr<ComposeTarget> c) {
  if (!c) return;
  bury_depth_image_locked(c->image), c->cleared = false, ++c->park.parks;
  g_stand_ins_gone.push_back(std::move(c));
}
void hand_clears_on_locked(const DepthTarget& from, DepthTarget& to) {
  if (from.clear_pending) to.clear_pending = true, to.clear_value = from.clear_value, depth_written(to);
  if (from.stencil_clear_pending) to.stencil_clear_pending = true, to.stencil_value = from.stencil_value;
}
// Nothing at the address has an image. One of the size asked for comes back if it is kept; what stood there, a clear that waits, goes among the sizes under its own.
void depth_size_back_locked(uint64_t address, uint32_t w, uint32_t h, bool make) {
  auto kept = g_depth_sizes.find({address, w, h});
  const bool there = kept != g_depth_sizes.end() && ((kept->second.depth && kept->second.depth->image.image) || (kept->second.colour && kept->second.colour->image.image));
  if (!there) {
    if (make) g_depth_meant[address] = {w, h};
    return;
  }
  const auto d = g_depth.find(address);
  const auto c = g_compose.find(address | 1u);
  if ((d != g_depth.end() && d->second && d->second->park.away) || (c != g_compose.end() && c->second && c->second->park.away)) return;  // (parked, and it could not be made again just now)
  DepthOfSize next = std::move(kept->second);
  g_depth_sizes.erase(kept);
  if (d != g_depth.end()) {
    std::unique_ptr<DepthTarget> bare = std::move(d->second);
    g_depth.erase(d);
    if (bare && (bare->clear_pending || bare->stencil_clear_pending)) {
      const auto m = g_depth_meant.find(address);
      if (m != g_depth_meant.end() && m->second != std::pair{w, h}) {
        DepthOfSize& own = g_depth_sizes[{address, m->second.first, m->second.second}];
        own.used = vkhost::present::presented();
        if (own.depth) hand_clears_on_locked(*bare, *own.depth);
        else own.depth = std::move(bare);
      } else if (next.depth) hand_clears_on_locked(*bare, *next.depth);
      else next.depth = std::move(bare);
    }
    bury_depth_locked(std::move(bare));
  }
  if (c != g_compose.end()) {
    std::unique_ptr<ComposeTarget> bare = std::move(c->second);
    g_compose.erase(c), bury_stand_in_locked(std::move(bare));
  }
  g_depth_meant[address] = {w, h};  // (whatever stands there from now on: its image may go again with a clear waiting, and that clear is this size's)
  if (next.depth) g_depth[address] = std::move(next.depth);
  if (next.colour) g_compose[address | 1u] = std::move(next.colour);
  ++g_gone_by_chip.back;
}
