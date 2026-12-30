// title_copy.inl (2026-12-26): the title's texture copies (list slots 85, CopyTextureRegion with flags, and 86, CopyResource with flags) where neither side has an image of ours:
// the texels move from title memory to title memory, each side in the lay-out it has (plain rows, or the tiles xg.cpp knows). Included by d3d12x.cpp behind the texture caches.
// copy_title_texture() runs on the replay thread at the copy's place in its list, without a lock held. It waits for the dispatches and queued copies that write its source or its
// destination, as the processor's reads do (replay::sync_compute_for_read), and works at once: what draws and dispatches before it read of the destination as a texture was taken over into
// images when they were recorded. The texture caches are told (title_textures_rewritten): they look at a few places of a texture once a picture, and a row written into an atlas can
// lie beside all of them. Bytes that are there already are not written, and nobody is told.
struct TitlePlane {  // one subresource: element (x, y, z), a texel or a block of 4 x 4, stands at base + rows[y] + columns[x] + slices[z], or in plain rows
  std::shared_ptr<const xg::TextureChain> chain;       // keeps the tables
  const uint32_t *rows = nullptr, *columns = nullptr;  // null: plain rows
  uint64_t base = 0, pitch = 0, slice_pitch = 0;
  uint32_t width = 0, height = 0, depth = 0;           // in elements
  uint32_t bytes = 0, block = 1;                       // of an element; its texels on a side
  uint32_t mip = 0, first_slice = 0;
};
bool title_block_format(DXGI_FORMAT f) {
  return (f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC5_SNORM) || (f >= DXGI_FORMAT_BC6H_TYPELESS && f <= DXGI_FORMAT_BC7_UNORM_SRGB);
}
uint32_t title_element_bytes(DXGI_FORMAT f) {  // 0: unknown
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, d.Width = d.Height = 64, d.DepthOrArraySize = d.MipLevels = 1, d.Format = f, d.SampleDesc.Count = 1;
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  xg::TextureLayoutInfo info;
  const char* why = nullptr;
  return xg::texture_layout_info(d, info, &why) ? info.element_bytes : 0u;
}
bool title_plane(const TitleCopySide& s, TitlePlane& p, std::string& why) {
  if (s.address < 0x10000 || s.address >> 40) return why = "no address in title memory", false;
  const DXGI_FORMAT format = s.type == 1 ? s.foot.Footprint.Format : s.desc.Format;
  p.block = title_block_format(format) ? 4 : 1;
  if (s.type == 1) {
    const auto& f = s.foot.Footprint;
    p.bytes = title_element_bytes(format);
    p.width = (f.Width + p.block - 1) / p.block, p.height = (f.Height + p.block - 1) / p.block, p.depth = std::max(1u, f.Depth);
    p.base = s.address + s.foot.Offset, p.pitch = f.RowPitch, p.slice_pitch = p.pitch * p.height;
    if (!p.bytes || !p.width || !p.height || (p.height > 1 && p.pitch < uint64_t(p.width) * p.bytes)) return why = "a footprint that cannot be", false;
    return true;
  }
  const D3D12_RESOURCE_DESC& d = s.desc;
  if (d.Dimension < D3D12_RESOURCE_DIMENSION_TEXTURE1D || d.Dimension > D3D12_RESOURCE_DIMENSION_TEXTURE3D) return why = "a subresource of a buffer", false;
  p.chain = xg::texture_chain(d);
  if (p.chain->why || p.chain->levels.empty()) return why = std::format("{}: it would need an image of ours", p.chain->why ? p.chain->why : "no levels"), false;
  const bool volume = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
  const uint32_t mips = uint32_t(p.chain->levels.size()), slices = volume ? 1u : std::max<uint32_t>(1, d.DepthOrArraySize);
  p.mip = s.subresource % mips, p.first_slice = s.subresource / mips;
  if (p.first_slice >= slices) return why = "another plane, or no such subresource", false;
  xg::TextureLayoutInfo info;
  const char* text = nullptr;
  if (!xg::texture_layout_info(d, info, &text)) return why = text ? text : "no lay-out", false;
  const xg::TextureAxes& a = p.chain->levels[p.mip];
  p.rows = a.rows.data(), p.columns = a.columns.data(), p.base = s.address, p.bytes = info.element_bytes;
  p.width = a.width, p.height = a.height, p.depth = volume ? std::max<uint32_t>(1, uint32_t(d.DepthOrArraySize) >> p.mip) : 1u;
  return true;
}
// Where slice z of the subresource begins, from where its slice 0 (of the resource) lies.
bool title_slice(const TitleCopySide& s, const TitlePlane& p, uint32_t z, uint64_t& at) {
  if (!p.rows) return at = z * p.slice_pitch, true;
  at = 0;
  if (!(z += p.first_slice)) return true;
  if (!xg::texture_element_offset(s.desc, p.mip, 0, 0, z, at, nullptr)) return false;
  return at -= uint64_t(p.rows[0]) + p.columns[0], true;
}
// One row of elements out of title memory, or into it (-1: not accessible, 0: the same was there, 1: written). No object with a destructor beside __try.
bool title_row_out(uint8_t* to, const uint8_t* row, const uint32_t* columns, uint32_t x, uint32_t n, uint32_t bytes) {
  __try {
    if (!columns) return std::memcpy(to, row + size_t(x) * bytes, size_t(n) * bytes), true;
    for (uint32_t k = 0; k < n; ++k, to += bytes) {
      const uint8_t* const e = row + columns[x + k];
      switch (bytes) {
        case 1: *to = *e; break;
        case 2: std::memcpy(to, e, 2); break;
        case 4: std::memcpy(to, e, 4); break;
        case 8: std::memcpy(to, e, 8); break;
        case 16: std::memcpy(to, e, 16); break;
        default: std::memcpy(to, e, bytes);
      }
    }
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
int title_row_in(uint8_t* row, const uint8_t* from, const uint32_t* columns, uint32_t x, uint32_t n, uint32_t bytes) {
  __try {
    if (!columns) {
      row += size_t(x) * bytes;
      if (!std::memcmp(row, from, size_t(n) * bytes)) return 0;
      return std::memcpy(row, from, size_t(n) * bytes), 1;
    }
    int written = 0;
    for (uint32_t k = 0; k < n; ++k, from += bytes) {
      uint8_t* const e = row + columns[x + k];
      if (std::memcmp(e, from, bytes)) std::memcpy(e, from, bytes), written = 1;
    }
    return written;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}
// Every texture that begins in [lo, hi) is taken up again from memory at its next use, in this picture still. Its image goes: a row that a draw or dispatch remembers of it holds for the rest of the
// picture while that is there (SeenRow). (g_compose_lock)
void title_textures_rewritten_locked(uint64_t lo, uint64_t hi) {
  const auto away = [](vkhost::compute::Image& im) { if (im.image) retire_title_image(std::move(im)), im = vkhost::compute::Image{}; };
  const auto each = [&](auto& textures, const auto& mark) {
    typename std::remove_reference_t<decltype(textures)>::key_type from{};
    std::get<0>(from) = lo;
    for (auto it = textures.lower_bound(from); it != textures.end() && std::get<0>(it->first) < hi; ++it) mark(it->second);
  };
  each(g_tiled_textures, [&](TiledTexture& s) {  // no places known: measured again, and never the sample it had
    away(s.image), s.later = nullptr;
    s.checked_present = s.gone = ~0ull, s.places = {}, s.sample = ~s.sample, s.quiet = s.looks = s.put_off = 0;
  });
  each(g_layered_textures, [&](LayeredTexture& s) { away(s.image), s.later = nullptr, s.checked_present = s.gone = ~0ull, s.sample = ~s.sample; });
  each(g_array_textures, [](ArrayTexture& s) { s.checked_present = ~0ull, s.sample = ~s.sample; });
  each(g_title_textures, [](TitleTexture& s) { s.checked_present = ~0ull; });  // (compared whole)
}
void title_textures_rewritten(uint64_t lo, uint64_t hi) {
  std::lock_guard g(g_compose_lock);
  title_textures_rewritten_locked(lo, hi);
}
// A region of one subresource. `written`: something in the destination has changed.
bool copy_title_region(const TitleCopySide& to, const TitleCopySide& from, uint32_t x, uint32_t y, uint32_t z, const D3D12_BOX* box, bool& written, std::string& what) {
  TitlePlane d, s;
  if (!title_plane(to, d, what)) return what = "destination: " + what, false;
  if (!title_plane(from, s, what)) return what = "source: " + what, false;
  if (d.bytes != s.bytes) return what = std::format("elements of {} bytes into elements of {}", s.bytes, d.bytes), false;
  uint32_t sx = 0, sy = 0, sz = 0, w = s.width, h = s.height, n = s.depth;
  if (box) {
    if (box->right <= box->left || box->bottom <= box->top || box->back <= box->front) return what = "an empty box", true;
    sx = box->left / s.block, sy = box->top / s.block, sz = box->front;
    const uint32_t ex = (box->right + s.block - 1) / s.block, ey = (box->bottom + s.block - 1) / s.block;
    if (ex > s.width || ey > s.height || box->back > s.depth)
      return what = "a box beyond its source", false;
    w = ex - sx, h = ey - sy, n = box->back - sz;
  }
  const uint32_t dx = x / d.block, dy = y / d.block;
  if (dx >= d.width || dy >= d.height || z >= d.depth) return what = "a place outside its destination", false;
  w = std::min(w, d.width - dx), h = std::min(h, d.height - dy), n = std::min(n, d.depth - z);
  const size_t line = size_t(w) * d.bytes, size = line * h * n;
  if (size > (256ull << 20)) return what = "over 256 MiB", false;
  // what still writes there goes first
  const auto wait = [&](const TitleCopySide& side, const TitlePlane& p, uint32_t x0, uint32_t y0, uint32_t z0) {
    uint64_t first = 0, last = 0;
    if (!title_slice(side, p, z0, first) || !title_slice(side, p, z0 + n - 1, last)) return false;
    uint64_t lo = uint64_t(y0) * p.pitch + uint64_t(x0) * p.bytes, hi = uint64_t(y0 + h - 1) * p.pitch + uint64_t(x0 + w) * p.bytes;
    if (p.rows) {
      const auto r = std::minmax_element(p.rows + y0, p.rows + y0 + h), c = std::minmax_element(p.columns + x0, p.columns + x0 + w);
      lo = uint64_t(*r.first) + *c.first, hi = uint64_t(*r.second) + *c.second + p.bytes;
    }
    lo += p.base + std::min(first, last), hi += p.base + std::max(first, last);
    if (hi <= lo || hi >> 40) return false;
    replay::sync_compute_for_read(lo, hi - lo);
    return true;
  };
  if (!wait(from, s, sx, sy, sz) || !wait(to, d, dx, dy, z)) return what = "no place in title memory", false;
  vkhost::compute::reach_uploads();  // (2026-12-27) textures named so far have what was there before
  // all of it is read before anything is written: the two may lie over each other, and a source that cannot be read leaves the destination as it was
  static thread_local std::vector<uint8_t> all;
  if (all.capacity() > (32u << 20) && size < (8u << 20)) all = {};
  all.resize(size);
  for (uint32_t k = 0; k < n; ++k) {
    uint64_t at = 0;
    if (!title_slice(from, s, sz + k, at)) return what = "its source has no such slice", false;
    for (uint32_t r = 0; r < h; ++r) {
      const uint64_t row = s.base + at + (s.rows ? uint64_t(s.rows[sy + r]) : uint64_t(sy + r) * s.pitch);
      if (!title_row_out(all.data() + (size_t(k) * h + r) * line, reinterpret_cast<const uint8_t*>(row), s.columns, sx, w, s.bytes)) return what = "its source cannot be read", false;
    }
  }
  for (uint32_t k = 0; k < n; ++k) {
    uint64_t at = 0;
    if (!title_slice(to, d, z + k, at)) return what = "its destination has no such slice", false;
    for (uint32_t r = 0; r < h; ++r) {
      const uint64_t row = d.base + at + (d.rows ? uint64_t(d.rows[dy + r]) : uint64_t(dy + r) * d.pitch);
      const int done = title_row_in(reinterpret_cast<uint8_t*>(row), all.data() + (size_t(k) * h + r) * line, d.columns, dx, w, d.bytes);
      if (done < 0) return what = "its destination cannot be written", false;
      written = written || done;
    }
  }
  what = std::format("title memory: {} to {}{}", from.type ? "rows" : "texture", to.type ? "rows" : "texture", written ? "" : ", the same was there");
  return true;
}
// Both sides in title memory, neither with an image of ours. False: nothing was copied (or not all of it), `what` says why. The texts name kinds, never addresses: the
// caller counts by them.
bool copy_title_texture(const TitleCopy& c, std::string& what) {
  bool written = false, ok = true;
  uint64_t bytes = 0, alignment = 0;
  const auto told = [&](uint64_t size) { if (written) title_textures_rewritten(c.dst.address, c.dst.address + std::max<uint64_t>(size, 1)); };
  if (!c.whole) {
    ok = copy_title_region(c.dst, c.src, c.x, c.y, c.z, c.boxed ? &c.box : nullptr, written, what);
    if (c.dst.type == 1) bytes = c.dst.foot.Offset + uint64_t(c.dst.foot.Footprint.RowPitch) * c.dst.foot.Footprint.Height * std::max(1u, c.dst.foot.Footprint.Depth);
    else xg::texture_size(c.dst.desc, bytes, alignment, nullptr);
    told(bytes);
    return ok;
  }
  const D3D12_RESOURCE_DESC &d = c.dst.desc, &s = c.src.desc;
  const bool buffers = d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && s.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
  const bool alike = d.Dimension == s.Dimension && d.Width == s.Width && d.Height == s.Height && d.DepthOrArraySize == s.DepthOrArraySize && d.MipLevels == s.MipLevels && d.Format == s.Format &&
                     d.Layout == s.Layout && d.SampleDesc.Count == s.SampleDesc.Count && (d.Layout || (d.Flags & 3) == (s.Flags & 3));
  if (buffers || alike) {  // byte for byte, whatever the lay-out is: also those xg.cpp has no addresses for
    uint64_t other = 0;
    if (buffers) bytes = std::min<uint64_t>(d.Width, s.Width);
    else if (!xg::texture_size(d, bytes, alignment, nullptr) || !xg::texture_size(s, other, alignment, nullptr) || bytes != other) bytes = 0;
    if (bytes && c.dst.address >= 0x10000 && c.src.address >= 0x10000 && !((c.dst.address + bytes) >> 40) && !((c.src.address + bytes) >> 40)) {
      const bool queued = replay::queue_title_copy(c.dst.address, c.src.address, bytes);  // behind the dispatches that are still on their way
      if (!queued) replay::sync_compute_for_read(c.src.address, bytes), replay::sync_compute_for_read(c.dst.address, bytes), vkhost::compute::reach_uploads();
      if (!queued && !copy_from_title_raw(reinterpret_cast<void*>(c.dst.address), reinterpret_cast<const void*>(c.src.address), size_t(bytes)))
        return title_textures_rewritten(c.dst.address, c.dst.address + bytes), what = "its memory cannot be read or written", false;
      title_textures_rewritten(c.dst.address, c.dst.address + bytes);
      return what = std::format("title memory: byte for byte{}", queued ? ", on the GPU" : ""), true;
    }
  }
  const auto count = [](const D3D12_RESOURCE_DESC& r) {
    const auto chain = r.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? nullptr : xg::texture_chain(r);
    return !chain ? 0u : uint32_t(std::max<size_t>(1, chain->levels.size())) * (r.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1u : std::max<uint32_t>(1, r.DepthOrArraySize));
  };
  const uint32_t n = count(d);
  if (!n || n != count(s)) return what = "resources of different shapes", false;
  for (uint32_t k = 0; k < n && ok; ++k) {
    TitleCopySide to = c.dst, from = c.src;
    to.type = from.type = 0, to.subresource = from.subresource = k;
    ok = copy_title_region(to, from, 0, 0, 0, nullptr, written, what);
  }
  xg::texture_size(d, bytes, alignment, nullptr);
  told(bytes);
  if (ok) what = std::format("title memory: whole textures{}", written ? "" : ", the same was there");
  return ok;
}
