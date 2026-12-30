// layers_later.inl (2026-12-27), part of d3d12x.cpp: the same for arrays and volumes (texels_later.inl). Where their elements lie is kept for each lay-out: it had been worked out for every
// element of every one that was new or changed, and their memory was asked of the system, emptied and given back each time (1 to 5 % of the replaying thread in exec361's prison yard).
struct LayersPlaces {
  std::vector<xg::TextureAxes> levels;  // of the first slice; [0]: the T#'s first level. As many as fit the sizes the host's levels have
  std::vector<uint64_t> delta;          // how far each slice is from the first: the same in every level
  static uint64_t place(const xg::TextureAxes& a, size_t element) { return uint64_t(a.rows[element / a.width]) + a.columns[element % a.width]; }
};
struct { uint64_t made = 0, bytes = 0; } g_layers_tally;  // (g_compose_lock)
std::shared_ptr<const LayersPlaces> layers_places_locked(const D3D12_RESOURCE_DESC& d, uint64_t layout_key, uint32_t mip, uint32_t slices, bool vol, bool bc, uint32_t tw, uint32_t th, uint32_t levels,
                                                         std::string& why) {
  static std::map<std::array<uint64_t, 2>, std::shared_ptr<const LayersPlaces>> kept;  // (g_compose_lock)
  auto& known = kept[{layout_key, mip | uint64_t(vol) << 8 | uint64_t(levels) << 16 | uint64_t(slices) << 32}];
  if (known) return known;
  auto made = std::make_shared<LayersPlaces>();
  const char* xw = nullptr;
  const auto level = [&](uint32_t m, xg::TextureAxes& a) {
    std::vector<uint64_t> rows, columns;
    if (!xg::texture_mip_axes(d, m, rows, columns, a.width, a.height, &xw, !vol) || rows.empty() || columns.empty()) return false;
    const auto r = std::minmax_element(rows.begin(), rows.end()), c = std::minmax_element(columns.begin(), columns.end());
    if (*r.second + *c.second > UINT32_MAX) return xw = "places beyond 4 GiB", false;
    a.rows.assign(rows.begin(), rows.end()), a.columns.assign(columns.begin(), columns.end()), a.lo = *r.first + *c.first, a.last = *r.second + *c.second;
    return true;
  };
  made->levels.emplace_back(), made->delta.assign(slices, 0);
  if (!level(mip, made->levels[0])) return kept.erase({layout_key, mip | uint64_t(vol) << 8 | uint64_t(levels) << 16 | uint64_t(slices) << 32}), why = std::format("layered XG: {}", xw ? xw : "?"), nullptr;
  uint64_t s0 = 0;
  if (slices > 1 && xg::texture_element_offset(d, mip, 0, 0, 0, s0, &xw)) {
    for (uint32_t z = 1; z < slices; ++z) {
      uint64_t sz = 0;
      if (!xg::texture_element_offset(d, mip, 0, 0, z, sz, &xw)) return why = std::format("layered slice {}: {}", z, xw ? xw : "?"), nullptr;
      made->delta[z] = sz - s0;
    }
  } else if (slices > 1) {  // XOR modes (arrays only): the layout's size per layer
    xg::TextureLayoutInfo li{};
    if (vol || !xg::texture_layout_info(d, li, &xw)) return why = std::format("layered XOR layout: {}", xw ? xw : "?"), nullptr;
    for (uint32_t z = 1; z < slices; ++z) made->delta[z] = li.size / slices * z;
  }
  for (uint32_t k = 1; k < levels; ++k) {
    const uint32_t lw = std::max(1u, tw >> k), lh = std::max(1u, th >> k);
    xg::TextureAxes a;
    if (!level(mip + k, a) || a.width != (bc ? (lw + 3) / 4 : lw) || a.height != (bc ? (lh + 3) / 4 : lh)) break;
    made->levels.push_back(std::move(a));
  }
  const auto all = std::shared_ptr<const LayersPlaces>(std::move(made));
  known = all;
  if (kept.size() > 128) kept.clear();
  return all;
}
struct LayersLater final : vkhost::compute::UploadWork {
  std::shared_ptr<const LayersPlaces> lay;
  uint64_t base = 0, lo = 0, top = 0, hi = 0;  // of the first level: one slice in [lo, top), all of them in [lo, hi)
  uint32_t slices = 1, levels = 1, bytes = 0;
  bool vol = false, whole = false;             // whole: the first level's slices in one read
  bool waits = false;                          // read by the replaying thread, which waits for what the chip still writes there
  size_t total = 0;
  std::array<size_t, 16> at{};                 // each level in the packed texels
  std::array<size_t, 64> element{};            // of each of the 64 places, in its slice
  std::array<uint64_t, 64> values{};
  std::array<uint64_t, 16> small_at{}, small_values{};
  bool read = true;
  void fill(uint8_t* to) override {
    try {
      take(to);
    } catch (const std::exception&) {  // (no memory)
      read = false;
    }
    if (read || waits) return;
    std::memset(to, 0, total);  // its memory went away after the replay had looked: the next look takes it up again
    if (const uint64_t n = ++g_texels_tally.unread; n <= 8 || (n & (n - 1)) == 0) log::warn("d3d12x: title memory of an array or volume at 0x{:x} went away before it was read (#{})", base, n);
  }
  void take(uint8_t* to) {
    static thread_local TexelScratch source;
    const auto get = [&](uint8_t* into, uint64_t from, size_t size) {
      const void* const p = reinterpret_cast<const void*>(base + from);
      return read = waits ? copy_from_title(into, p, size) : copy_from_title_raw(into, p, size);
    };
    const uint32_t word = std::min<uint32_t>(bytes, 8);
    const xg::TextureAxes& first = lay->levels[0];
    const size_t slice = size_t(first.width) * first.height * bytes;
    uint8_t* const src = source.room(size_t(whole ? hi - lo : top - lo));
    if (whole) get(src, lo, size_t(hi - lo));
    for (uint32_t z = 0, k = 0; z < slices && read; ++z) {
      if (!whole && !get(src, lo + lay->delta[z], size_t(top - lo))) break;
      const uint8_t* const from = src + (whole ? lay->delta[z] : 0);
      order_elements(first, bytes, from, lo, to + z * slice);
      for (; k < 64 && size_t(k) * (slices - 1) / 63 == z; ++k) std::memcpy(&values[k], from + (LayersPlaces::place(first, element[k]) - lo), word);
    }
    for (uint32_t k = 1; k < levels && read; ++k) {
      const xg::TextureAxes& a = lay->levels[k];
      const uint32_t ls = vol ? std::max(1u, slices >> k) : slices;
      const size_t n = size_t(a.width) * a.height, size = size_t(a.last + bytes - a.lo);
      uint8_t* const level = source.room(size);
      small_at[k - 1] = LayersPlaces::place(a, n / 2) + lay->delta[ls / 2];
      for (uint32_t z = 0; z < ls && get(level, a.lo + lay->delta[z], size); ++z) {
        order_elements(a, bytes, level, a.lo, to + at[k] + z * n * bytes);
        if (z == ls / 2) std::memcpy(&small_values[k - 1], level + (LayersPlaces::place(a, n / 2) - a.lo), word);
      }
    }
    source.rest();
  }
};
void texels_told() {  // (every 30 s)
  const vkhost::compute::LaterStats s = vkhost::compute::later_stats();
  static vkhost::compute::LaterStats was;
  static uint64_t reduced = 0, reduce_us = 0;
  if (s.given != was.given) {
    const uint64_t n = g_texels_tally.reduced, us = g_texels_tally.reduce_us;
    log::info("d3d12x: texels put there later, last 30 s: {} textures, {} by the helpers ({} ms), {} by who needed them ({} ms), {} waited for ({} ms); {} averaged on the processor ({} ms); {} gone before they were read",
              s.given - was.given, s.done - was.done, (s.busy_us - was.busy_us) / 1000, s.taken - was.taken, (s.taken_us - was.taken_us) / 1000, s.waited - was.waited, (s.wait_us - was.wait_us) / 1000,
              n - reduced, (us - reduce_us) / 1000, g_texels_tally.unread.load());
    was = s, reduced = n, reduce_us = us;
  }
}
