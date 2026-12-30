// title_blocks.inl: part of replay.cpp (2026-12-26). The title makes some of its block-compressed textures on the graphics chip: the characters' skin and clothes are drawn together, and a
// program writes the finished blocks as whole numbers, a texel of R32G32_UINT or R32G32B32A32_UINT for each block of 4 x 4. A texture copy then takes them into the BC texture. Here they go where
// that copy puts them: into the title's memory, each block to its place in that texture's lay-out. Whoever reads the texture finds them as if they had been loaded: the images made of it (one for each
// first level, number of levels and format that its T#s ask for), a further copy of the title's, the processor. Two steps among the dispatches: the blocks into rows, the rows to their places.
namespace {
struct BlockProgram {
  std::unique_ptr<vkhost::compute::Pipeline> pipe;
  bool begun = false;
  std::string why;
} g_block_program;  // (g_lock)
constexpr uint32_t kBlocksTag = 4000000001u;  // stands where a pipeline's number does, for its times (ComputeBatch::kSetTag is the one before)
bool block_program(std::string& why) {
  namespace vc = vkhost::compute;
  BlockProgram& p = g_block_program;
  if (!std::exchange(p.begun, true)) {
    try {
      const auto spv = gfx::ShaderCompiler::spirv().compile(
          "struct P { uint w, h, bytes, none; }; [[vk::push_constant]] P p;\n"
          "[[vk::binding(0)]] ByteAddressBuffer blocks; [[vk::binding(1)]] ByteAddressBuffer places; [[vk::binding(2)]] RWByteAddressBuffer title;\n"
          "[numthreads(16, 16, 1)] void main(uint3 t : SV_DispatchThreadID) {\n"
          "  if (t.x >= p.w || t.y >= p.h) return;\n"
          "  const uint to = places.Load(t.y * 4) + places.Load((p.h + t.x) * 4), from = (t.y * p.w + t.x) * p.bytes;\n"
          "  if (p.bytes == 16) title.Store4(to, blocks.Load4(from)); else title.Store2(to, blocks.Load2(from));\n"
          "}\n", L"main", L"cs_6_6");
      p.pipe = vc::create(std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(spv.data()), spv.size() / 4), "main",
                          {{0, vc::BindingType::storage_buffer}, {1, vc::BindingType::storage_buffer}, {2, vc::BindingType::storage_buffer}}, 16, vc::kPlainSets, &p.why);
    } catch (const std::exception& e) {
      p.why = e.what();
    }
    if (!p.pipe) log::warn("replay: the program that puts blocks into the title's textures could not be made: {}", p.why.substr(0, 200));
  }
  if (!p.pipe) why = "no program that puts them there";
  return p.pipe != nullptr;
}
}  // namespace
// Behind the draws that are sent already; whoever reads there waits for it (sync_compute_for_read).
bool queue_title_blocks(const TitleBlocks& b, std::string& why) {
  namespace gva = vkhost::gpuva;
  namespace vc = vkhost::compute;
  if (t_in_replay_lock || !b.image || !b.w || !b.h || !b.rows || !b.columns || (b.bytes != 8 && b.bytes != 16)) return why = "nothing to copy", false;
  const auto [top, bottom] = std::minmax_element(b.rows, b.rows + b.h);
  const auto [left, right] = std::minmax_element(b.columns, b.columns + b.w);
  const uint64_t lo = b.base + *top + *left, hi = b.base + *bottom + *right + b.bytes, start = lo & ~0xFFFFull;
  if ((lo & 7) || hi - lo > (256ull << 20) || (lo >> 32) != ((hi - 1) >> 32) || (lo >> 32) >= 256) return why = "a place no copy can reach", false;
  std::lock_guard g(g_lock);
  if (!block_program(why) || !batch_locked(why)) return false;
  gva::for_whom("blocks", 0);
  if (!gva::ensure(reinterpret_cast<const void*>(lo), size_t(hi - lo)) || !gva::mirrored(reinterpret_cast<const void*>(lo), size_t(hi - lo))) return why = "memory the graphics chip does not have", false;
  const VkBuffer title = gva::segment_buffer(uint32_t(lo >> 32));
  if (!title) return why = "memory the graphics chip does not have", false;
  const uint64_t blocks = uint64_t(b.w) * b.h * b.bytes, places = (uint64_t(b.w) + b.h) * 4;
  const bool own = blocks > kRegionBytes / 4;  // (much of them in a buffer of their own: the arena is the dispatches')
  if (g_slot_open && (g_arena_used + (own ? 0 : blocks) + places + 1024 > kRegionBytes || g_cbatch->pending() + 2 > vc::ComputeBatch::most_pending() || g_cbatch->direct_sets_left() == 0)) submit_compute_locked();
  if (!open_slot_locked(why)) return false;
  if (own) g_slot_slices[g_cbatch->slot()].push_back(vc::make_buffer(blocks));  // (stays until the slot is used again)
  const vc::Buffer& way = own ? g_slot_slices[g_cbatch->slot()].back() : arena_slice(blocks);
  const vc::Buffer& table = arena_slice(places);
  if (!way.buffer || !table.map) return why = "no memory for their way", false;
  std::vector<uint32_t> at(size_t(b.w) + b.h);  // counted from `start`; a row's may be negative for itself, never with a column's
  for (uint32_t y = 0; y < b.h; ++y) at[y] = uint32_t(b.base + b.rows[y] - start);
  std::copy_n(b.columns, b.w, at.begin() + b.h);
  std::memcpy(table.map, at.data(), size_t(places));
  vc::ComputeBatch::ImageRows p;
  p.level = b.level, p.layer = b.layer, p.x = b.x, p.y = b.y, p.w = b.w, p.h = b.h, p.row = b.w, p.rows = b.h;
  if (!g_cbatch->add_image_rows(*b.image, p, way.buffer, way.offset, &why)) return false;
  const std::array<vc::Direct, 3> bound = {vc::Direct{0, vc::BindingType::storage_buffer, {way.buffer, way.offset, blocks}}, vc::Direct{1, vc::BindingType::storage_buffer, {table.buffer, table.offset, places}},
                                           vc::Direct{2, vc::BindingType::storage_buffer, {title, start & 0xFFFFFFFFull, hi - start}}};
  const uint32_t push[4] = {b.w, b.h, b.bytes, 0};
  if (!g_cbatch->add_direct(*g_block_program.pipe, bound, {reinterpret_cast<const uint8_t*>(push), sizeof push}, (b.w + 15) / 16, (b.h + 15) / 16, 1, &why, kBlocksTag)) return false;
  add_range(g_pending_wr, lo, hi), g_batch_writes.push_back({lo, hi, 0});
  note_line(kLineBlocks, lo, hi, false);  // (line_stores.inl)
  mark_pending(lo, hi);
  g_batch_surfaces.insert(surface_of(b.surface)), g_batch_has_surfaces.store(true, std::memory_order_release);
  g_any_pending.store(true, std::memory_order_release);
  static std::atomic<uint64_t> n{0};
  if (const uint64_t k = ++n; k <= 4 || (k & (k - 1)) == 0) log::info("replay: blocks of a surface #{} on their way into a texture of the title's: {} x {} of {} bytes, 0x{:x} -> 0x{:x}", k, b.w, b.h, b.bytes, b.surface, lo);
  return true;
}
