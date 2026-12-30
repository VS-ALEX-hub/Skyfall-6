// title_texels.inl: part of replay.cpp (2026-12-27). Texels of images of ours to their places in textures in the title's memory, whatever lay-out those have (a texel at rows[y] + columns[x], as
// xg.cpp gives it): images_back.inl says which. As title_blocks.inl does it for blocks, but for texels of 1 to 16 bytes and for many levels and layers at a time: first all of them into rows in one
// buffer of our own, then the rows to their places, side by side. The queue does one after the other, so one buffer is enough for all batches. Nobody waits here; whoever reads there does.
namespace {
constexpr uint32_t kTexelsTag = 4000000002u;    // stands where a pipeline's number does, for its times (kBlocksTag is the one before)
constexpr uint64_t kTexelsWay = 8ull << 20;     // that buffer: the largest level there is has 512 x 512 x 16 bytes
struct TexelProgram {
  std::unique_ptr<vkhost::compute::Pipeline> pipe;
  vkhost::compute::Buffer way;
  bool begun = false;
  std::string why;
} g_texel_program;  // (g_lock)
bool texel_program(std::string& why) {
  namespace vc = vkhost::compute;
  TexelProgram& p = g_texel_program;
  if (!std::exchange(p.begun, true)) {
    try {
      const auto spv = gfx::ShaderCompiler::spirv().compile(
          "struct P { uint w, h, bytes, none; }; [[vk::push_constant]] P p;\n"
          "[[vk::binding(0)]] ByteAddressBuffer texels; [[vk::binding(1)]] ByteAddressBuffer places; [[vk::binding(2)]] RWByteAddressBuffer title;\n"
          "[numthreads(16, 16, 1)] void main(uint3 t : SV_DispatchThreadID) {\n"
          "  if (t.x >= p.w || t.y >= p.h) return;\n"
          "  const uint to = places.Load(t.y * 4) + places.Load((p.h + t.x) * 4), from = (t.y * p.w + t.x) * p.bytes;\n"
          "  if (p.bytes == 16) title.Store4(to, texels.Load4(from));\n"
          "  else if (p.bytes == 8) title.Store2(to, texels.Load2(from));\n"
          "  else if (p.bytes == 4) title.Store(to, texels.Load(from));\n"
          "  else {\n"  // a part of a word: the texels beside it are other lanes' (or not of this level)
          "    const uint mask = p.bytes == 2 ? 0xFFFFu : 0xFFu, at = (to & 3) * 8, v = (texels.Load(from & ~3u) >> ((from & 3) * 8)) & mask;\n"
          "    uint was; title.InterlockedAnd(to & ~3u, ~(mask << at), was); title.InterlockedOr(to & ~3u, v << at, was);\n"
          "  }\n"
          "}\n", L"main", L"cs_6_6");
      p.pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                          {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}, {2, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &p.why);
    } catch (const std::exception& e) {
      p.why = e.what();
    }
    if (p.pipe && !(p.way = vc::make_buffer(kTexelsWay)).buffer) p.pipe.reset(), p.why = "no memory for the way";
    if (!p.pipe) log::warn("replay: the program that puts texels into the title's textures could not be made: {}", p.why.substr(0, 200));
  }
  if (!p.pipe) why = "no program that puts them there";
  return p.pipe != nullptr;
}
}  // namespace
// How many of them are on their way; `why`: of the last one that is not. Also while a dispatch is being put together, as long as that has taken nothing of the batch yet.
size_t queue_title_texels(std::span<const TitleBlocks> parts, std::string& why) {
  namespace gva = vkhost::gpuva;
  namespace vc = vkhost::compute;
  if (parts.empty()) return 0;
  std::unique_lock g(g_lock, std::defer_lock);
  if (!t_in_replay_lock) g.lock();
  if (!texel_program(why) || !batch_locked(why)) return 0;
  struct On { const TitleBlocks* b; uint64_t lo, hi, at, bytes; VkBuffer title; bool there = true; };
  const bool joined = images_back().joined;
  std::vector<On> round;
  uint64_t used = 0;
  size_t done = 0;
  const auto room = [&](uint64_t arena, uint32_t commands) {
    if (g_slot_open && (g_arena_used + arena + 1024 > kRegionBytes || g_cbatch->pending() + commands > vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() == 0)) submit_compute_locked();
    return open_slot_locked(why);
  };
  const auto rows_of = [](const TitleBlocks& b) {
    vc::ComputeBatch::ImageRows p;
    p.level = b.level, p.layer = b.layer, p.x = b.x, p.y = b.y, p.w = b.w, p.h = b.h, p.row = b.w, p.rows = b.h;
    return p;
  };
  const auto put = [&] {  // the rows of this round to their places
    if (joined && !round.empty()) {  // (2026-12-27) first all of them into the buffer, side by side: every copy had two barriers of its own, 80 times a picture
      std::vector<vc::ComputeBatch::RowsCopy> copies(round.size());
      for (size_t k = 0; k < round.size(); ++k) copies[k].image = round[k].b->image, copies[k].part = rows_of(*round[k].b), copies[k].offset = round[k].at;
      if (!room(0, 2)) { round.clear(), used = 0; return; }
      g_cbatch->add_images_rows(copies, g_texel_program.way.buffer, &why);
      for (size_t k = 0; k < round.size(); ++k) round[k].there = copies[k].there;
    }
    std::vector<uint32_t> at;
    std::vector<const On*> beside;  // since the last one that waited for those before it
    for (const On& o : round) {
      if (!o.there) continue;
      const TitleBlocks& b = *o.b;
      const uint64_t start = o.lo & ~0xFFFFull, places = (uint64_t(b.w) + b.h) * 4;
      if (!room(places, 1)) break;
      const vc::Buffer& table = arena_slice(places);
      if (!table.map) { why = "no memory for their places"; break; }
      at.resize(size_t(b.w) + b.h);  // counted from `start`; a row's may be negative for itself, never with a column's
      for (uint32_t y = 0; y < b.h; ++y) at[y] = uint32_t(b.base + b.rows[y] - start);
      std::copy_n(b.columns, b.w, at.begin() + b.h);
      std::memcpy(table.map, at.data(), size_t(places));
      const std::array<vc::Direct, 3> bound = {vc::Direct{0, vc::BindingType::storage_buffer, {g_texel_program.way.buffer, o.at, (o.bytes + 3) & ~3ull}},
                                               vc::Direct{1, vc::BindingType::storage_buffer, {table.buffer, table.offset, places}},
                                               vc::Direct{2, vc::BindingType::storage_buffer, {o.title, start & 0xFFFFFFFFull, ((o.hi + 3) & ~3ull) - start}}};
      const uint32_t push[4] = {b.w, b.h, b.bytes, 0};
      // (Side by side: levels and layers of one texture lie beside each other, and the copies end with a barrier. Two textures may share memory: then in their order.)
      const bool behind = std::any_of(beside.begin(), beside.end(), [&](const On* x) { return x->b->surface != b.surface && o.lo < x->hi && o.hi > x->lo; });
      if (behind) beside.clear();
      beside.push_back(&o);
      if (overlap_on()) g_cbatch->title_dispatch(behind);
      if (!g_cbatch->add_direct(*g_texel_program.pipe, bound, {reinterpret_cast<const uint8_t*>(push), sizeof push}, (b.w + 15) / 16, (b.h + 15) / 16, 1, &why, kTexelsTag)) break;
      const uint64_t lo = o.lo & ~3ull, hi = (o.hi + 3) & ~3ull;
      add_range(g_pending_wr, lo, hi), g_batch_writes.push_back({lo, hi, 0});
      note_line(kLineBlocks, lo, hi, false);  // (line_stores.inl)
      mark_pending(lo, hi);
      g_batch_surfaces.insert(surface_of(b.surface)), g_batch_has_surfaces.store(true, std::memory_order_release);
      g_any_pending.store(true, std::memory_order_release);
      ++done;
    }
    round.clear(), used = 0;
  };
  gva::for_whom("texels", 0);
  for (const TitleBlocks& b : parts) {
    if (!b.image || !b.w || !b.h || !b.rows || !b.columns || !(b.bytes == 1 || b.bytes == 2 || b.bytes == 4 || b.bytes == 8 || b.bytes == 16)) { why = "nothing to copy"; continue; }
    const auto [top, bottom] = std::minmax_element(b.rows, b.rows + b.h);
    const auto [left, right] = std::minmax_element(b.columns, b.columns + b.w);
    On o{&b, b.base + *top + *left, b.base + *bottom + *right + b.bytes, 0, uint64_t(b.w) * b.h * b.bytes, VK_NULL_HANDLE};
    const uint64_t takes = (o.bytes + 255) & ~255ull;
    if ((o.lo & (std::min(b.bytes, 4u) - 1)) || o.hi - o.lo > (256ull << 20) || (o.lo >> 32) != ((o.hi - 1) >> 32) || (o.lo >> 32) >= 256 || takes > kTexelsWay) { why = "a place no copy can reach"; continue; }
    if (!gva::ensure(reinterpret_cast<const void*>(o.lo), size_t(o.hi - o.lo)) || !gva::mirrored(reinterpret_cast<const void*>(o.lo), size_t(o.hi - o.lo)) || !(o.title = gva::segment_buffer(uint32_t(o.lo >> 32)))) {
      why = "memory the graphics chip does not have";
      continue;
    }
    settle_stores(o.lo, o.hi - o.lo);  // (line_stores.inl)
    if (used + takes > kTexelsWay) put();
    if (!joined) {
      if (!room(0, 2)) break;
      if (!g_cbatch->add_image_rows(*b.image, rows_of(b), g_texel_program.way.buffer, used, &why)) continue;
    }
    o.at = used, used += takes;
    round.push_back(o);
  }
  put();
  g_order_due = true;
  return done;
}
void values_for_test(int way) { g_line_stores = way; }
