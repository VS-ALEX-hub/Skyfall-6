// mesh_space.inl (2026-12-27), part of d3d12x.cpp: one place in memory for what the mesh programs put out.
// The chip runs a mesh program ahead of its batch, and the draws read what it left there, 3 to 30 KiB a group. Every batch had slices of its own for it until it was over, with room for all the groups a call may
// have; only the chip knows how many it has, and it uses a tenth of the room. With 32 batches on their way that came to 264 to 360 MiB (exec365), and for the sake of memory the rests of the passes (mesh_rest.inl)
// had 16,384 groups a picture: 46 calls of the prison cell used them up, and the counts of the 12 behind them were waited for, 75 ms a picture. After each of these waits the chip had nothing to do.
// The queue runs in order, and ahead of a batch's mesh programs stands a barrier behind everything before it (Batch::Impl::record_pre: all commands, what they wrote -> compute reads and writes). So a batch may
// write where the one before it read. One buffer is enough for all of them. A batch that has filled it is sent, and the next one begins at the front.
// GDK_MESH_SPACE=0: slices of the batch's own, as before; 1: only the rests lie here; 2, or not set: the output of every mesh program. GDK_MESH_SPACE_MB: its size, 64. What the processor is to look at
// (GDK_MESH_COMPARE, a recorded picture) has slices of its own as before.
// (2026-12-27, speed) Room by guess was most of what lay there: in exec383's cell 3,001 MiB a picture for groups that needed some 290, 41 batches a picture sent because it was full, and 1,044 draws a
// picture for the groups a call might have beyond its room; the processor had got further ahead of the chip, so fewer numbers of groups were known. Now the chip takes the room when it has read the
// number (Batch::mesh_place), for the programs that can look up where it lies (mesh_lists::kPlaced), behind the pieces of the others. The processor only guesses what a batch may come to, and sends it when half as
// much again, and an eighth of the place, would not fit any more. Should a batch come to more all the same, calls are missing in that picture, and the log says so. GDK_MESH_PLACED=0: as before.
struct MeshSpace {  // guarded by g_compose_lock
  vkhost::compute::Buffer buf;  // `room` bytes, and the table for the chip's places
  VkDeviceSize room = 0;
  static constexpr VkDeviceSize kTable = VkDeviceSize(vkhost::compute::Batch::kMostCounts) * 16;
  std::unordered_map<uint32_t, uint32_t> finds;  // the pipelines whose mesh program looks its place up: bytes a group, with its list
  VkDeviceSize wished = 0, most_wished = 0, most_placed = 0;  // what the chip may take in the pending batch; for the log
  uint64_t placed = 0, wished_groups = 0;
  // (2026-12-27) The margin follows what the batches really came to: `over` is the most that some 4 MiB of guesses came to, as a part of them, and is forgotten within some ten pictures. A batch is sent when twice that (at
  // least half as much again as was guessed) and an eighth of the place would not fit: what is expected fills half of it, the other half is the reserve for the surprise. In exec386's cell a whole picture's groups come to some 140 MiB.
  // Should a call find no room all the same it is missing in that picture; then rooms by what each program ever had serve for 10 s (MeshCounts::joined), which lose none. GDK_MESH_GUESS=0: half as much again, always.
  static constexpr uint64_t kRefuge = 10000;
  double over = 1;
  VkDeviceSize thought = 0, came = 0;
  uint64_t refuge_until = 0, all_came = 0, all_thought = 0;
  double factor() const { return g_mesh_counts.guess_on() ? std::clamp(2 * over, 1.5, 8.0) : 1.5; }
  VkDeviceSize guarded(VkDeviceSize w) const { return VkDeviceSize(double(w) * factor()); }
  void learn(const std::vector<MeshCounts::Asked>& asked, const std::vector<uint32_t>& seen) {  // a batch is over
    bool lost = false;
    for (size_t k = 0; k < asked.size() && k < seen.size(); ++k) {
      if (!asked[k].wish) continue;
      const auto it = finds.find(uint32_t(asked[k].key >> 46));
      if (it == finds.end()) continue;
      const uint32_t n = seen[k] == ~0u ? 0u : seen[k] & 0x7FFFFFFFu;
      lost = lost || (seen[k] != ~0u && seen[k] >> 31);
      thought += wish_bytes(it->second, asked[k].wish), came += n ? wish_bytes(it->second, n) : 0;
      all_thought += wish_bytes(it->second, asked[k].wish), all_came += n ? wish_bytes(it->second, n) : 0;
    }
    if (thought >= room / 16 && thought) {
      const double r = double(came) / double(thought);
      over = r > over ? r : over - (over - r) * 0.002, thought = came = 0;
    }
    if (lost && g_mesh_counts.guess_on()) refuge_until = GetTickCount64() + kRefuge;
  }
  // Why a call went the old way, since the last line of the log.
  enum No : uint32_t { kNew, kText, kSlots, kLarge, kRefuged, kRefused, kNos };
  std::array<uint64_t, kNos> no{};
  std::unordered_map<uint32_t, No> why;           // the pipelines that do not look their place up
  std::unordered_map<uint32_t, uint32_t> turned;  // ... whose draws could not take it: how often. The third time is the last.
  static constexpr uint32_t kTries = 3;
  // Whether the chip is to choose the place of this call.
  bool take_call(uint32_t pso, uint32_t groups) {
    if (!buf.map || mode() != 2) return false;
    const auto w = why.find(pso);
    const auto r = turned.find(pso);
    const bool never = r != turned.end() && r->second >= kTries, hides = refuge_until && GetTickCount64() < refuge_until;
    if (!never && !hides && places(pso, groups)) return true;
    return ++no[never ? kRefused : !finds.contains(pso) ? (w == why.end() ? kNew : w->second) : hides ? kRefuged : kLarge], false;
  }
  void refuse(uint32_t pso, const char* because) {
    finds.erase(pso), ++turned[pso], ++no[kRefused];
    if (static uint32_t told = 0; ++told <= 20) log::info("d3d12x: pso {}: the chip cannot choose the place for its mesh output: {}", pso, because);
  }
  // Whether `n` bytes more by the processor's choice, `w` by the chip's, fit with the others of the pending batch.
  bool fits(VkDeviceSize n, VkDeviceSize w = 0) const {
    const VkDeviceSize all = wished + w;
    return used + n + guarded(all) + (all ? room / 8 : 0) <= room;
  }
  VkDeviceSize wish_bytes(uint32_t group_bytes, uint32_t groups) const { return VkDeviceSize(group_bytes) * (VkDeviceSize(groups) + 1); }
  // A call of this pipeline that may have so many groups: whether the chip is to choose its place.
  bool places(uint32_t pso, uint32_t groups) const {
    if (!buf.map || mode() != 2) return false;
    const auto it = finds.find(pso);
    if (it == finds.end()) return false;
    return guarded(wish_bytes(it->second, groups)) + room / 8 <= room;
  }
  vkhost::compute::Batch::MeshPlace place() const { return {buf.buffer, buf.offset, uint32_t(used), uint32_t(room)}; }
  void took(uint32_t to) { most_placed = std::max<VkDeviceSize>(most_placed, to); }
  VkDeviceSize used = 0, most = 0;  // of the pending batch; the most a batch had since the last line of the log
  bool refused = false;             // no memory for it
  std::unordered_map<uint32_t, uint32_t> group_bytes;  // by pipeline, as its last draw had them
  uint64_t slices = 0, bytes = 0, elsewhere = 0, sent = 0, since = 0;
  static int mode() {
    static const int v = [] { const char* e = GDK_ENV("GDK_MESH_SPACE"); return e && *e ? std::clamp(std::atoi(e), 0, 2) : 2; }();
    return v;
  }
  static VkDeviceSize wanted() {
    static const VkDeviceSize v = [] { const char* e = GDK_ENV("GDK_MESH_SPACE_MB"); return VkDeviceSize(e && *e ? std::clamp(std::atoi(e), 8, 1024) : 64) << 20; }();
    return v;
  }
  static constexpr VkDeviceSize up(VkDeviceSize n) { return (n + 255) & ~VkDeviceSize(255); }
  bool open(VkDeviceSize size) {
    if (buf.map || refused) return buf.map != nullptr;
    buf = vkhost::compute::make_buffer(size + kTable);
    refused = !buf.map, room = size;
    return !refused;
  }
  // Behind what the pending batch has here; without `map`: there is no room.
  vkhost::compute::Buffer take(VkDeviceSize bytes_wanted) {
    const VkDeviceSize n = up(bytes_wanted);
    if (!buf.map || !fits(n)) return vkhost::compute::Buffer{};
    vkhost::compute::Buffer v = vkhost::compute::view_buffer(buf.buffer, buf.offset + used, n);
    v.map = static_cast<uint8_t*>(buf.map) + used;
    used += n, most = std::max(most, used);
    return v;
  }
  // `b` is being recorded. Should its batch have been sent after take(), it is the first of the next one: its place is taken there, too.
  void hold(const vkhost::compute::Buffer& b) {
    if (buf.map && b.buffer == buf.buffer && b.offset >= buf.offset && b.offset - buf.offset < room) used = std::max(used, b.offset - buf.offset + b.size);
  }
  void turn() { most_wished = std::max(most_wished, wished), used = 0, wished = 0; }  // the pending batch is sent, or let go
  uint64_t used_only = 0, all_written = 0;  // (2026-12-29, GDK_MESH_USED) calls of mesh programs with parameters since the last line: by the text that writes only those of used vertices, by an older one
  void tell() {
    const uint64_t now = GetTickCount64();
    if (!since) since = now;
    if (now - since < 10000) return;
    if (used_only || all_written)
      log::info("d3d12x: mesh programs with parameters, last {:.0f} s: {} calls write only what vertices of triangles that are left carry (GDK_MESH_USED), {} write all: {}", double(now - since) / 1000, used_only, all_written,
                !all_written ? "none" : mesh_lists::form() < 3 ? "GDK_MESH_USED=0" : "the store has not got their new text or its pipeline (vk-prebuild)");
    used_only = all_written = 0;
    if (slices || elsewhere)
      log::info("d3d12x: mesh output in one place of {} MiB, last {:.0f} s: {} pieces with {} MiB of room, at most {} MiB in a batch; {} batches sent because it was full; {} pieces found no room there", room >> 20,
                double(now - since) / 1000, slices, bytes >> 20, most >> 20, sent, elsewhere);
    if (MeshCounts& m = g_mesh_counts; placed || m.unplaced || std::any_of(no.begin(), no.end(), [](uint64_t n) { return n != 0; })) {
      log::info("d3d12x: mesh output placed by the chip, last {:.0f} s: {} calls that might have had {} groups had {}; {} calls with {} groups found no room and are missing; a batch might have come to {} MiB and came to {} of {} "
                "at most; {} programs look their place up (GDK_MESH_PLACED)", double(now - since) / 1000, placed, wished_groups, m.placed_groups, m.unplaced, m.unplaced_groups, most_wished >> 20, most_placed >> 20, room >> 20, finds.size());
      log::info("d3d12x: mesh output, the guess: {} MiB thought of, {} came; a batch goes at {:.2f} times its guess (GDK_MESH_GUESS); the place chosen by the processor for {} calls: {} of programs not drawn yet, {} whose text without "
                "places is all the store has, {} with other slots, {} too large, {} for 10 s after a loss, {} whose draw cannot", all_thought >> 20, all_came >> 20, factor(), no[kNew] + no[kText] + no[kSlots] + no[kLarge] + no[kRefuged] + no[kRefused],
                no[kNew], no[kText], no[kSlots], no[kLarge], no[kRefuged], no[kRefused]);
      m.placed_groups = m.unplaced = m.unplaced_groups = 0;
    }
    placed = wished_groups = 0, most_wished = most_placed = 0, all_thought = all_came = 0, no = {};
    since = now, slices = bytes = elsewhere = sent = 0, most = 0;
  }
};
MeshSpace g_mesh_space;
// (g_compose_lock) Room for the output of `groups` groups. rest: of a call's rest (MeshCounts::kChip); own: the processor will look at it.
vkhost::compute::Buffer mesh_slice_locked(uint32_t pso, uint32_t groups, uint32_t group_bytes, bool rest, bool own) {
  MeshSpace& s = g_mesh_space;
  const VkDeviceSize n = VkDeviceSize(groups) * group_bytes;
  if (MeshSpace::mode()) s.group_bytes[pso] = group_bytes;
  if (!own && MeshSpace::mode() >= (rest ? 1 : 2) && s.open(MeshSpace::wanted())) {
    if (vkhost::compute::Buffer b = s.take(n); b.map) {
      ++s.slices, s.bytes += n;
      return b;
    }
    ++s.elsewhere;
  }
  return arena_slice_locked(n);
}
