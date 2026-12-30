// texels_later.inl (2026-12-27), part of d3d12x.cpp: what a new title texture's texels take, apart from the thread that replays (vkhost/uploads_later.inl: who does it, and when it has to be done).
// Reading the title's memory, putting the elements in order and averaging what the host keeps smaller are one piece of work a texture (TexelsLater, LayersLater). The replaying thread has looked before
// whether every page of it can be read, and no work on its way to the chip writes there; else it does all of it itself, as before. What the record of a texture says of its contents, for the looks of
// the pictures to come, is taken from the very bytes that were put into the image: a change behind that is noticed as it was.
// GDK_TEXTURE_HELPERS=0: all as before. GDK_FAST_REDUCE=0: averaged texel by texel.

// The first page of the title's memory between the two that cannot be read (an address in it); 0: all of them can. One byte of each: a texture of 256 x 256 lies in some twenty.
static uint64_t title_page_missing(uint64_t from, uint64_t to) {
  volatile uint64_t at = from;
  __try {
    for (uint64_t next = from; next < to; at = next = (next & ~0xFFFull) + 0x1000) {
      const uint8_t seen = *reinterpret_cast<const volatile uint8_t*>(next);
      (void)seen;
    }
    return 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return at;
  }
}
static bool title_pages_there(uint64_t from, uint64_t to) { return !title_page_missing(from, to); }
// Memory a thread keeps from texture to texture: neither emptied first nor given back, but for the largest.
struct TexelScratch {
  std::unique_ptr<uint8_t[]> at;
  size_t held = 0;
  uint8_t* room(size_t bytes) {
    if (bytes > held) {
      at.reset(), held = 0;
      at = std::make_unique_for_overwrite<uint8_t[]>(std::max<size_t>(bytes, 1u << 16)), held = std::max<size_t>(bytes, 1u << 16);
    }
    return at.get();
  }
  void rest(size_t most = 2u << 20) { if (held > most) at.reset(), held = 0; }
};
// The elements of one level, taken from `from`, which holds the title's memory from offset `begin` on, and written one behind the other.
void order_elements(const xg::TextureAxes& a, uint32_t bytes, const uint8_t* from, uint64_t begin, uint8_t* to) {
  const auto move = [&](auto width) {  // (an element's size known to the compiler is one move)
    for (const uint32_t r : a.rows) {
      const uint8_t* const row = from + (r - begin);
      for (const uint32_t c : a.columns) std::memcpy(to, row + c, width), to += width;
    }
  };
  if (bytes == 8) move(std::integral_constant<size_t, 8>{});
  else if (bytes == 16) move(std::integral_constant<size_t, 16>{});
  else if (bytes == 4) move(std::integral_constant<size_t, 4>{});
  else if (bytes == 2) move(std::integral_constant<size_t, 2>{});
  else if (bytes == 1) move(std::integral_constant<size_t, 1>{});
  else move(size_t(bytes));
}
// (2026-12-09, 2026-12-23) A level averaged to 1 / `by` of its size: `channels` UNORM channels of 8 or 16 bits as they are, rounded; else (0) into RGBA8, cut off (the channel order kept).
bool fast_reduce_on() {
  static const bool on = [] { const char* v = GDK_ENV("GDK_FAST_REDUCE"); return !(v && *v == '0'); }();
  return on;
}
size_t reduced_bytes(uint32_t w, uint32_t h, uint32_t by, uint32_t channels, uint32_t bytes) { return size_t(std::max(1u, w / by)) * std::max(1u, h / by) * (channels ? bytes : 4u); }
void reduce_texels(VkFormat vf, const uint8_t* packed, size_t size, uint32_t tw, uint32_t th, uint32_t reduce, uint32_t channels, uint32_t bytes, uint8_t* to, bool fast) {
  const uint32_t rw = std::max(1u, tw / reduce), rh = std::max(1u, th / reduce);
  if (channels) {
    const uint32_t cb = bytes / channels;
    for (uint32_t y = 0; y < rh; ++y)
      for (uint32_t x = 0; x < rw; ++x)
        for (uint32_t c = 0; c < channels; ++c) {
          uint32_t sum = 0, n = 0;
          for (uint32_t sy = y * reduce; sy < std::min(th, (y + 1) * reduce); ++sy)
            for (uint32_t sx = x * reduce; sx < std::min(tw, (x + 1) * reduce); ++sx, ++n) {
              const uint8_t* q = packed + (size_t(sy) * tw + sx) * bytes + c * cb;
              sum += cb == 2 ? q[0] | uint32_t(q[1]) << 8 : q[0];
            }
          const uint32_t v = n ? (sum + n / 2) / n : 0;
          *to++ = uint8_t(v);
          if (cb == 2) *to++ = uint8_t(v >> 8);
        }
    return;
  }
  const bool bc1 = vf == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || vf == VK_FORMAT_BC1_RGBA_SRGB_BLOCK, bc3 = vf == VK_FORMAT_BC3_UNORM_BLOCK || vf == VK_FORMAT_BC3_SRGB_BLOCK;
  const TexelKind kind = bc1 ? TexelKind::bc1 : bc3 ? TexelKind::bc3 : TexelKind::rgba8;
  if (fast && reduces_quickly(kind, tw, th, reduce) && size >= (kind == TexelKind::rgba8 ? size_t(tw) * th * 4 : size_t(tw / 4) * (th / 4) * bytes)) {
    std::vector<uint8_t> two_rows(size_t(rw) * 8 + 16);
    texels_reduced(kind, packed, tw, th, reduce, two_rows.data(), [&](const uint8_t* row) { std::memcpy(to, row, size_t(rw) * 4), to += size_t(rw) * 4; });
    return;
  }
  const std::vector<uint8_t> rgba = texels_to_rgba8(vf, std::vector<uint8_t>(packed, packed + size), tw, th);
  for (uint32_t y = 0; y < rh; ++y)
    for (uint32_t x = 0; x < rw; ++x)
      for (uint32_t c = 0; c < 4; ++c) {
        uint32_t sum = 0, n = 0;
        for (uint32_t dy = 0; dy < reduce; ++dy)
          for (uint32_t dx = 0; dx < reduce; ++dx) {
            const uint32_t sx = x * reduce + dx, sy = y * reduce + dy;
            if (sx < tw && sy < th) sum += rgba[(size_t(sy) * tw + sx) * 4 + c], ++n;
          }
        *to++ = uint8_t(n ? sum / n : 0);
      }
}
struct TextureTexelsTally {  // for the log
  std::atomic<uint64_t> unread{0}, reduced{0}, reduce_us{0};
} g_texels_tally;
// The texels of one two-dimensional texture and what its record says of them (TiledTexture::settle).
struct TexelsLater final : vkhost::compute::UploadWork {
  std::shared_ptr<const xg::TextureChain> chain;
  uint64_t base = 0, lo = 0, hi = 0;                           // the title's memory it reads: [base + lo, base + hi)
  uint32_t mip = 0, levels = 1, bytes = 0, step = 8, width = 0, height = 0;
  uint32_t reduce = 1, channels = 0;                           // (reduce_texels)
  VkFormat format = VK_FORMAT_UNDEFINED;                       // the title's
  std::array<size_t, 16> at{}, size{};                         // of each level, in order
  std::array<uint64_t, 64> places{}, values{};
  std::array<uint64_t, 15> small_at{}, small_values{};
  uint32_t small_n = 0;
  std::vector<std::pair<uint64_t, uint64_t>> pages;
  bool read = false;                                           // false: its memory went away meanwhile. The image is empty, and the next look takes the texture up again
  size_t total() const { return reduce > 1 ? reduced_bytes(width, height, reduce, channels, bytes) : at[levels - 1] + size[levels - 1]; }
  void fill(uint8_t* to) override {
    try {
      read = take(to);
    } catch (const std::exception&) {  // (no memory)
      read = false;
    }
    if (read) return;
    std::memset(to, 0, total()), pages.clear();
    if (const uint64_t n = ++g_texels_tally.unread; n <= 8 || (n & (n - 1)) == 0) log::warn("d3d12x: title memory of a texture at 0x{:x} (+0x{:x}) went away before it was read (#{})", base + lo, hi - lo, n);
  }
  bool take(uint8_t* to) {
    static thread_local TexelScratch source, ordered;
    uint8_t* const src = source.room(size_t(hi - lo));
    if (!copy_from_title_raw(src, reinterpret_cast<const void*>(base + lo), size_t(hi - lo))) return false;
    const auto word = [&](uint64_t place) { uint64_t v = 0; return std::memcpy(&v, src + (place - lo), step), v; };
    for (size_t k = 0; k < places.size(); ++k) values[k] = word(places[k]);
    small_n = levels - 1;
    for (uint32_t k = 1; k < levels; ++k) {
      const xg::TextureAxes& a = chain->levels[mip + k];
      small_at[k - 1] = uint64_t(a.rows[a.height / 2]) + a.columns[a.width / 2], small_values[k - 1] = word(small_at[k - 1]);  // (the one that is looked at)
    }
    if (hi - lo > (1u << 20))
      for (uint64_t page = (base + lo) & ~0xFFFFull; page < base + hi; page += 0x10000) {
        const uint64_t place = std::clamp<uint64_t>(page + 0x8000, base + lo, base + hi - 8) - base;
        pages.push_back({place, word(place)});
      }
    if (reduce > 1) {
      const auto t = std::chrono::steady_clock::now();
      uint8_t* const all = ordered.room(size[0]);
      order_elements(chain->levels[mip], bytes, src, lo, all);
      reduce_texels(format, all, size[0], width, height, reduce, channels, bytes, to, fast_reduce_on());
      ordered.rest();
      ++g_texels_tally.reduced, g_texels_tally.reduce_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count());
    } else {
      for (uint32_t k = 0; k < levels; ++k) order_elements(chain->levels[mip + k], bytes, src, lo, to + at[k]);
    }
    source.rest();
    return true;
  }
};
// Less than this is read and put in order in the time it takes to hand it over.
constexpr size_t kTexelsAtOnce = 6u << 10;
