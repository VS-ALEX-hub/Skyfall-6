// trees_out.inl: part of replay.cpp, behind spared.inl (2026-12-29): GDK_PLAY_TREES (trees_out.h) at work. dispatch asks takes about every dispatch. (g_lock)
namespace trees_out_at_work {
bool on() {
  static const bool v = trees_out::asked([](const char* n) -> const char* { return std::getenv(n); }, no_rays_at_work::on());
  return v;
}
struct State {
  std::unordered_map<uint32_t, uint64_t> of;  // pipeline -> its program's key
  uint32_t out = 0, heads = 0, sizes = 0, copies = 0, told = 0, unpriced = 0;  // told: heads whose size was put right ahead of the question
  uint64_t us = 0, told_at = 0, present = 0;
  std::string problem;
} g_trees_out;
std::string line(const State& s, uint64_t now, uint64_t shown) {
  const uint64_t pictures = std::max<uint64_t>(shown - s.present, 1);
  return std::format("replay: PLAY MODE: no trees for rays (GDK_PLAY_TREES), last {:.0f} s, {} pictures: {} passes of the tree builder left out, {:.0f} a picture, some {:.1f} ms of the chip a picture by their share in exec404 ({} without a price); "
                     "ran: {} for heads, {} for sizes ({} told {} bytes), {} copies{}",
                     double(now - s.told_at) / 1000, pictures, s.out, double(s.out) / double(pictures), double(s.us) / 1000 / double(pictures), s.unpriced, s.heads, s.sizes, s.told, trees_out::kBytes, s.copies,
                     s.problem.empty() ? "" : "; the last that was not told: " + s.problem);
}
// The head's word 1 of the tree at `tree`, in the order of the title's work.
bool tell(uint64_t tree, std::string& why) {
  namespace gva = vkhost::gpuva;
  const uint64_t at = tree + 4;
  if (!batch_locked(why)) return false;
  if (!gva::ensure(reinterpret_cast<const void*>(tree), 64) || !gva::mirrored(reinterpret_cast<const void*>(tree), 64)) return why = std::format("the chip does not see 0x{:x}", tree), false;
  const VkBuffer to = gva::segment_buffer(uint32_t(at >> 32));
  std::string err;
  settle_stores(at, 4);  // (line_stores.inl)
  if (!to || !open_slot_locked(why) || !g_cbatch->add_fill(to, at & 0xFFFFFFFFull, 4, trees_out::kLastUnit, &err)) return why += err, false;
  note_line(kLineFill, at, at + 4, false);
  if (vkhost::stretches::on()) vkhost::stretches::line(std::format("K fill {:x} 0 4", at));
  add_range(g_pending_wr, at, at + 4), g_batch_writes.push_back({at, at + 4, 0, 0, 0, 0, true});
  mark_pending(at, at + 4, true);
  g_any_pending.store(true, std::memory_order_release);
  return true;
}
// What becomes of a pass: true: nothing is to be done for it.
bool leave_out(State& s, uint64_t key, const Dispatch& d, bool (*tells)(uint64_t, std::string&)) {
  switch (trees_out::does(key)) {
    case trees_out::Does::head: return ++s.heads, false;
    case trees_out::Does::copies: return ++s.copies, false;
    case trees_out::Does::sizes: {
      ++s.sizes;
      std::string why = "another question";
      if (const uint64_t tree = trees_out::asked_of(d.arg_table); tree && tells(tree, why)) ++s.told;  // (not told: the head says 0, and the answer is 64 bytes)
      else s.problem = why;
      return false;
    }
    default: break;
  }
  const uint32_t us = trees_out::price(key);
  return ++s.out, s.us += us, s.unpriced += !us, true;
}
bool takes(const Dispatch& d, const ProgramFacts& f) {
  if (!f.arg_table || !f.readable || !on()) return false;
  State& s = g_trees_out;
  const auto [it, fresh] = s.of.try_emplace(d.pso_id, 0);
  if (fresh) it->second = rays_out::key_of(lean_code_key(f.container));
  const uint64_t now = GetTickCount64();
  if (!s.told_at) {
    s.told_at = now, s.present = vkhost::present::presented();
    log::warn("replay: PLAY MODE: GDK_PLAY_TREES: the title's trees for rays are not built, since no ray walks them; it is told that each takes {} bytes", trees_out::kBytes);
  } else if (now - s.told_at >= 10000) {
    const uint64_t shown = vkhost::present::presented();
    log::info("{}", line(s, now, shown));
    log::info("replay: PLAY MODE: {} times the memory behind an argument of the passes that ran was not gone through for meshes (GDK_PLAY_TREE_READS=1: it is)", std::exchange(g_mesh_looks_spared, 0));
    s.out = s.heads = s.sizes = s.copies = s.told = s.unpriced = 0, s.us = 0, s.told_at = now, s.present = shown, s.problem.clear();
  }
  return it->second && leave_out(s, it->second, d, tell);
}
}  // namespace trees_out_at_work
