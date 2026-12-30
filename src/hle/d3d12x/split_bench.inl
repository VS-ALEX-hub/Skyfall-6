// split_bench.inl (2026-12-29), part of split_test.inl: WHOLE draws. Made-up lists (pipelines with programs of the console's code, root views, constants, textures, vertex and index lists, passes with
// one and two targets and depth alone, mesh calls whose place the chip chooses, clears, copies, values) go through replay_list, execute_draw, execute_draw_fast, the batch and the recording thread to the driver,
// and every word that is handed to Vulkan on the way is written down (Tape): the pipelines, what each descriptor set holds, push constants, vertices and instances, passes, barriers, copies, submissions, in their
// order. One thread's tape is compared with two threads', word by word, and the pictures that come out with each other.
//   The driver's functions are looked at where this program file keeps their addresses (its import table), so nothing in the code that runs the game knows of it.
//   What a word means that may differ from one replay to the next though nothing else does is put in other words: a slice of the draws' memory by what stands in it, a descriptor set by what it holds. Time stamps,
//   queries and their pools are left out: which draws get some hangs on the clock.
// It needs the environment of a game (GDK_REPLAY_FAST and others are read once), so selftest-park starts this program once more with GDK_TEST_ONLY=split. There: GDK_SPLIT_ROUNDS=<n> replays (1,000),
// GDK_SPLIT_SEED=<n>.
struct Tape {
  std::mutex m;
  std::atomic<bool> on{false};
  std::unordered_map<VkCommandBuffer, std::vector<uint64_t>> lists;
  std::unordered_map<VkDescriptorSet, std::map<uint64_t, std::array<uint64_t, 4>>> sets;
  std::vector<uint64_t> sent;
  struct Memory { VkDeviceMemory memory = VK_NULL_HANDLE; VkDeviceSize at = 0, size = 0; };
  std::unordered_map<VkBuffer, Memory> buffers;
  std::unordered_map<VkDeviceMemory, uint8_t*> maps;
  uint64_t orders = 0, draws = 0;
  void begin() {
    std::lock_guard g(m);
    lists.clear(), sent.clear(), orders = draws = 0;
    on.store(true);
  }
  std::vector<uint64_t> end() {
    on.store(false);
    std::lock_guard g(m);
    return std::move(sent);
  }
  template <class T> static uint64_t word(T v) {
    uint64_t w = 0;
    static_assert(sizeof v <= 8);
    std::memcpy(&w, &v, sizeof v);
    return w;
  }
  void order(VkCommandBuffer cb, uint32_t what, std::initializer_list<uint64_t> words, std::span<const uint64_t> more = {}) {  // (m)
    auto& to = lists[cb];
    to.push_back(uint64_t(what) << 32 | (words.size() + more.size())), to.insert(to.end(), words), to.insert(to.end(), more.begin(), more.end());
    ++orders;
  }
  // (2026-12-30, the review) A table of images found at run time by its rows alone: where they stand hangs on its multiplier, and that on which one served the program last.
  static uint64_t table_words(const uint8_t* at) {
    std::array<std::array<uint32_t, 4>, sizeof(LeanOpenTable) / 16> rows;
    std::memcpy(rows.data(), at, sizeof rows);
    std::sort(rows.begin() + 1, rows.end()), rows[0] = {};
    return gdk::quick_hash({reinterpret_cast<const uint8_t*>(rows.data()), sizeof rows});
  }
  // (m) A buffer: a small piece of the draws' memory is what stands in it.
  std::array<uint64_t, 3> buffer(VkBuffer b, VkDeviceSize offset, VkDeviceSize range) {
    const auto it = buffers.find(b);
    if (it != buffers.end() && it->second.size == (8u << 20) && range && range <= 16384)
      if (const auto map = maps.find(it->second.memory); map != maps.end() && map->second)
        return {0xA7E4Aull, range == ((sizeof(LeanOpenTable) + 255) & ~size_t(255)) ? table_words(map->second + it->second.at + offset) : gdk::quick_hash({map->second + it->second.at + offset, size_t(range)}), range};
    if (it != buffers.end() && it->second.size == (8u << 20)) return {0xA7E4Bull, 0, range};  // (a large one: written by the chip)
    // Another of ours is known by its size (those for the numbers of groups lie ready in a pile, and which is on top hangs on when the chip is done with the last), the title's memory by its handle.
    if (it != buffers.end()) return {0xA7E4Cull << 40 | it->second.size, offset & 0xFFFFFF, range};  // (the dispatches' memory is a ring of regions of 16 MiB)
    return {word(b), offset, range};
  }
};
Tape& tape() { static Tape& t = *new Tape; return t; }
enum TapeOrder : uint32_t {
  tPipeline = 1, tSet, tPush, tDraw, tDrawIndexed, tDrawIndirect, tDrawIndexedIndirect, tDispatch, tDispatchBase, tDispatchIndirect, tBarrier, tBegin, tEnd, tViewport, tScissor, tIndices, tStencil, tCull, tFront, tBiasOn, tBias,
  tCopyBuffer, tCopyImage, tToImage, tToBuffer, tFill, tUpdate, tClearColour, tClearDepth, tClearIn, tSubmit
};
constexpr const char* kTapeNames[] = {"-", "pipeline", "descriptor set", "push constants", "draw", "indexed draw", "draw by the chip's numbers", "indexed draw by the chip's numbers", "dispatch", "part of a dispatch",
                                      "dispatch by the chip's numbers", "barrier", "pass begins", "pass ends", "viewport", "scissor", "index list", "stencil reference", "sides", "front", "depth bias on", "depth bias", "copy", "image copy",
                                      "copy to an image", "copy from an image", "fill", "update", "colour clear", "depth clear", "clear in a pass", "submission"};
template <class T> void tape_words(std::vector<uint64_t>& to, const T& v) {  // a plain structure without pointers
  static_assert(std::is_trivially_copyable_v<T>);
  uint64_t w[(sizeof(T) + 7) / 8] = {};
  std::memcpy(w, &v, sizeof v);
  to.insert(to.end(), std::begin(w), std::end(w));
}
#define GDK_TAPED(name) static inline PFN_##name real_##name = nullptr
struct TapeCalls {
  GDK_TAPED(vkCmdBindPipeline); GDK_TAPED(vkCmdBindDescriptorSets); GDK_TAPED(vkCmdPushConstants); GDK_TAPED(vkCmdDraw); GDK_TAPED(vkCmdDrawIndexed); GDK_TAPED(vkCmdDrawIndirect); GDK_TAPED(vkCmdDrawIndexedIndirect);
  GDK_TAPED(vkCmdDispatch); GDK_TAPED(vkCmdDispatchBase); GDK_TAPED(vkCmdDispatchIndirect); GDK_TAPED(vkCmdPipelineBarrier); GDK_TAPED(vkCmdBeginRendering); GDK_TAPED(vkCmdEndRendering); GDK_TAPED(vkCmdSetViewport);
  GDK_TAPED(vkCmdSetScissor); GDK_TAPED(vkCmdBindIndexBuffer); GDK_TAPED(vkCmdSetStencilReference); GDK_TAPED(vkCmdSetCullMode); GDK_TAPED(vkCmdSetFrontFace); GDK_TAPED(vkCmdSetDepthBiasEnable); GDK_TAPED(vkCmdSetDepthBias);
  GDK_TAPED(vkCmdCopyBuffer); GDK_TAPED(vkCmdCopyImage); GDK_TAPED(vkCmdCopyBufferToImage); GDK_TAPED(vkCmdCopyImageToBuffer); GDK_TAPED(vkCmdFillBuffer); GDK_TAPED(vkCmdUpdateBuffer); GDK_TAPED(vkCmdClearColorImage);
  GDK_TAPED(vkCmdClearDepthStencilImage); GDK_TAPED(vkCmdClearAttachments);
  GDK_TAPED(vkUpdateDescriptorSets); GDK_TAPED(vkAllocateDescriptorSets); GDK_TAPED(vkBeginCommandBuffer); GDK_TAPED(vkQueueSubmit); GDK_TAPED(vkCreateBuffer); GDK_TAPED(vkBindBufferMemory); GDK_TAPED(vkMapMemory); GDK_TAPED(vkDestroyBuffer);
#undef GDK_TAPED
  static bool on() { return tape().on.load(std::memory_order_relaxed); }
  static uint64_t w32(uint32_t a, uint32_t b = 0) { return uint64_t(a) | uint64_t(b) << 32; }
#define GDK_TAPE(...) if (on()) { Tape& t = tape(); std::lock_guard g(t.m); __VA_ARGS__; }
  static void VKAPI_CALL bind_pipeline(VkCommandBuffer cb, VkPipelineBindPoint p, VkPipeline x) { GDK_TAPE(t.order(cb, tPipeline, {uint64_t(p), Tape::word(x)})) real_vkCmdBindPipeline(cb, p, x); }
  static void VKAPI_CALL bind_sets(VkCommandBuffer cb, VkPipelineBindPoint p, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet* s, uint32_t nd, const uint32_t* d) {
    GDK_TAPE({
      std::vector<uint64_t> w;
      for (uint32_t k = 0; k < n; ++k)
        for (const auto& [at, v] : t.sets[s[k]]) w.push_back(at), w.insert(w.end(), v.begin(), v.end());
      for (uint32_t k = 0; k < nd; ++k) w.push_back(d[k]);
      t.order(cb, tSet, {uint64_t(p), Tape::word(l), w32(first, n)}, w);
    })
    real_vkCmdBindDescriptorSets(cb, p, l, first, n, s, nd, d);
  }
  static void VKAPI_CALL push(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags f, uint32_t at, uint32_t n, const void* v) {
    GDK_TAPE({
      std::vector<uint64_t> w((n + 7) / 8);
      std::memcpy(w.data(), v, n);
      t.order(cb, tPush, {Tape::word(l), f, w32(at, n)}, w);
    })
    real_vkCmdPushConstants(cb, l, f, at, n, v);
  }
  static void VKAPI_CALL draw(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { GDK_TAPE(++t.draws, t.order(cb, tDraw, {w32(a, b), w32(c, d)})) real_vkCmdDraw(cb, a, b, c, d); }
  static void VKAPI_CALL draw_indexed(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) {
    GDK_TAPE(++t.draws, t.order(cb, tDrawIndexed, {w32(a, b), w32(c, uint32_t(d)), e})) real_vkCmdDrawIndexed(cb, a, b, c, d, e);
  }
  static void VKAPI_CALL draw_indirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize at, uint32_t n, uint32_t s) { GDK_TAPE(++t.draws, t.order(cb, tDrawIndirect, {at, w32(n, s)})) real_vkCmdDrawIndirect(cb, b, at, n, s); }
  static void VKAPI_CALL draw_indexed_indirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize at, uint32_t n, uint32_t s) {
    GDK_TAPE(++t.draws, t.order(cb, tDrawIndexedIndirect, {at, w32(n, s)})) real_vkCmdDrawIndexedIndirect(cb, b, at, n, s);
  }
  static void VKAPI_CALL dispatch(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c) { GDK_TAPE(t.order(cb, tDispatch, {w32(a, b), c})) real_vkCmdDispatch(cb, a, b, c); }
  static void VKAPI_CALL dispatch_base(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z, uint32_t a, uint32_t b, uint32_t c) {
    GDK_TAPE(t.order(cb, tDispatchBase, {w32(x, y), w32(z, a), w32(b, c)})) real_vkCmdDispatchBase(cb, x, y, z, a, b, c);
  }
  static void VKAPI_CALL dispatch_indirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize at) { GDK_TAPE(t.order(cb, tDispatchIndirect, {at})) real_vkCmdDispatchIndirect(cb, b, at); }
  static void VKAPI_CALL barrier(VkCommandBuffer cb, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags d, uint32_t n, const VkMemoryBarrier* m, uint32_t nb, const VkBufferMemoryBarrier* bb, uint32_t ni,
                                 const VkImageMemoryBarrier* im) {
    GDK_TAPE({
      std::vector<uint64_t> w;
      for (uint32_t k = 0; k < n; ++k) w.push_back(w32(m[k].srcAccessMask, m[k].dstAccessMask));
      for (uint32_t k = 0; k < nb; ++k) w.push_back(w32(bb[k].srcAccessMask, bb[k].dstAccessMask));
      for (uint32_t k = 0; k < ni; ++k) w.push_back(w32(im[k].srcAccessMask, im[k].dstAccessMask)), w.push_back(w32(im[k].oldLayout, im[k].newLayout)), w.push_back(Tape::word(im[k].image)), tape_words(w, im[k].subresourceRange);
      t.order(cb, tBarrier, {w32(a, b), d}, w);
    })
    real_vkCmdPipelineBarrier(cb, a, b, d, n, m, nb, bb, ni, im);
  }
  static void VKAPI_CALL begin_rendering(VkCommandBuffer cb, const VkRenderingInfo* r) {
    GDK_TAPE({
      std::vector<uint64_t> w;
      const auto put = [&](const VkRenderingAttachmentInfo* a) {
        if (!a) return w.push_back(0);
        w.push_back(Tape::word(a->imageView)), w.push_back(w32(a->imageLayout, a->loadOp)), w.push_back(a->storeOp);
        if (a->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) tape_words(w, a->clearValue);
      };
      for (uint32_t k = 0; k < r->colorAttachmentCount; ++k) put(&r->pColorAttachments[k]);
      put(r->pDepthAttachment), put(r->pStencilAttachment);
      t.order(cb, tBegin, {w32(r->renderArea.offset.x, r->renderArea.offset.y), w32(r->renderArea.extent.width, r->renderArea.extent.height), w32(r->layerCount, r->flags)}, w);
    })
    real_vkCmdBeginRendering(cb, r);
  }
  static void VKAPI_CALL end_rendering(VkCommandBuffer cb) { GDK_TAPE(t.order(cb, tEnd, {})) real_vkCmdEndRendering(cb); }
  static void VKAPI_CALL viewport(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport* v) {
    GDK_TAPE({ std::vector<uint64_t> w; for (uint32_t k = 0; k < n; ++k) tape_words(w, v[k]); t.order(cb, tViewport, {first}, w); }) real_vkCmdSetViewport(cb, first, n, v);
  }
  static void VKAPI_CALL scissor(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D* v) {
    GDK_TAPE({ std::vector<uint64_t> w; for (uint32_t k = 0; k < n; ++k) tape_words(w, v[k]); t.order(cb, tScissor, {first}, w); }) real_vkCmdSetScissor(cb, first, n, v);
  }
  static void VKAPI_CALL index_buffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize at, VkIndexType type) {
    GDK_TAPE({ const auto it = t.buffers.find(b); const bool ours = it != t.buffers.end(); t.order(cb, tIndices, {ours ? 0 : Tape::word(b), ours ? 0 : at, uint64_t(type)}); }) real_vkCmdBindIndexBuffer(cb, b, at, type);
  }
  static void VKAPI_CALL stencil(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v) { GDK_TAPE(t.order(cb, tStencil, {w32(f, v)})) real_vkCmdSetStencilReference(cb, f, v); }
  static void VKAPI_CALL cull(VkCommandBuffer cb, VkCullModeFlags f) { GDK_TAPE(t.order(cb, tCull, {f})) real_vkCmdSetCullMode(cb, f); }
  static void VKAPI_CALL front(VkCommandBuffer cb, VkFrontFace f) { GDK_TAPE(t.order(cb, tFront, {uint64_t(f)})) real_vkCmdSetFrontFace(cb, f); }
  static void VKAPI_CALL bias_on(VkCommandBuffer cb, VkBool32 v) { GDK_TAPE(t.order(cb, tBiasOn, {v})) real_vkCmdSetDepthBiasEnable(cb, v); }
  static void VKAPI_CALL bias(VkCommandBuffer cb, float a, float b, float c) { GDK_TAPE(t.order(cb, tBias, {Tape::word(a), Tape::word(b), Tape::word(c)})) real_vkCmdSetDepthBias(cb, a, b, c); }
  static void VKAPI_CALL copy_buffer(VkCommandBuffer cb, VkBuffer a, VkBuffer b, uint32_t n, const VkBufferCopy* r) {
    GDK_TAPE({ std::vector<uint64_t> w; for (uint32_t k = 0; k < n; ++k) w.push_back(t.buffers.contains(a) ? 0 : r[k].srcOffset), w.push_back(t.buffers.contains(b) ? 0 : r[k].dstOffset), w.push_back(r[k].size); t.order(cb, tCopyBuffer, {}, w); })
    real_vkCmdCopyBuffer(cb, a, b, n, r);
  }
  static void VKAPI_CALL copy_image(VkCommandBuffer cb, VkImage a, VkImageLayout la, VkImage b, VkImageLayout lb, uint32_t n, const VkImageCopy* r) {
    GDK_TAPE({ std::vector<uint64_t> w; for (uint32_t k = 0; k < n; ++k) tape_words(w, r[k]); t.order(cb, tCopyImage, {Tape::word(a), Tape::word(b)}, w); }) real_vkCmdCopyImage(cb, a, la, b, lb, n, r);
  }
  static void VKAPI_CALL to_image(VkCommandBuffer cb, VkBuffer a, VkImage b, VkImageLayout l, uint32_t n, const VkBufferImageCopy* r) {
    GDK_TAPE(t.order(cb, tToImage, {Tape::word(b), n})) real_vkCmdCopyBufferToImage(cb, a, b, l, n, r);
  }
  static void VKAPI_CALL to_buffer(VkCommandBuffer cb, VkImage a, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy* r) {
    GDK_TAPE(t.order(cb, tToBuffer, {Tape::word(a), n})) real_vkCmdCopyImageToBuffer(cb, a, l, b, n, r);
  }
  static void VKAPI_CALL fill(VkCommandBuffer cb, VkBuffer b, VkDeviceSize at, VkDeviceSize n, uint32_t v) { GDK_TAPE(t.order(cb, tFill, {t.buffers.contains(b) ? 0 : at, n, v})) real_vkCmdFillBuffer(cb, b, at, n, v); }
  static void VKAPI_CALL update(VkCommandBuffer cb, VkBuffer b, VkDeviceSize at, VkDeviceSize n, const void* v) {
    GDK_TAPE(t.order(cb, tUpdate, {t.buffers.contains(b) ? 0 : at, n, gdk::quick_hash({static_cast<const uint8_t*>(v), size_t(n)})})) real_vkCmdUpdateBuffer(cb, b, at, n, v);
  }
  static void VKAPI_CALL clear_colour(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearColorValue* c, uint32_t n, const VkImageSubresourceRange* r) {
    GDK_TAPE({ std::vector<uint64_t> w; tape_words(w, *c); for (uint32_t k = 0; k < n; ++k) tape_words(w, r[k]); t.order(cb, tClearColour, {Tape::word(i)}, w); }) real_vkCmdClearColorImage(cb, i, l, c, n, r);
  }
  static void VKAPI_CALL clear_depth(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearDepthStencilValue* c, uint32_t n, const VkImageSubresourceRange* r) {
    GDK_TAPE({ std::vector<uint64_t> w; tape_words(w, *c); t.order(cb, tClearDepth, {Tape::word(i)}, w); }) real_vkCmdClearDepthStencilImage(cb, i, l, c, n, r);
  }
  static void VKAPI_CALL clear_in(VkCommandBuffer cb, uint32_t n, const VkClearAttachment* a, uint32_t nr, const VkClearRect* r) {
    GDK_TAPE({ std::vector<uint64_t> w; for (uint32_t k = 0; k < n; ++k) tape_words(w, a[k]); for (uint32_t k = 0; k < nr; ++k) tape_words(w, r[k]); t.order(cb, tClearIn, {}, w); }) real_vkCmdClearAttachments(cb, n, a, nr, r);
  }
  static void VKAPI_CALL update_sets(VkDevice d, uint32_t n, const VkWriteDescriptorSet* w, uint32_t nc, const VkCopyDescriptorSet* c) {
    GDK_TAPE({
      for (uint32_t k = 0; k < n; ++k) {
        auto& set = t.sets[w[k].dstSet];
        for (uint32_t e = 0; e < w[k].descriptorCount; ++e) {
          std::array<uint64_t, 4> v{uint64_t(w[k].descriptorType)};
          if (w[k].pBufferInfo && (w[k].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || w[k].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)) {
            const auto b = t.buffer(w[k].pBufferInfo[e].buffer, w[k].pBufferInfo[e].offset, w[k].pBufferInfo[e].range);
            v[1] = b[0], v[2] = b[1], v[3] = b[2];
          } else if (w[k].pImageInfo) v[1] = Tape::word(w[k].pImageInfo[e].imageView), v[2] = Tape::word(w[k].pImageInfo[e].sampler), v[3] = w[k].pImageInfo[e].imageLayout;
          set[uint64_t(w[k].dstBinding) << 32 | (w[k].dstArrayElement + e)] = v;
        }
      }
    })
    real_vkUpdateDescriptorSets(d, n, w, nc, c);
  }
  static VkResult VKAPI_CALL allocate_sets(VkDevice d, const VkDescriptorSetAllocateInfo* i, VkDescriptorSet* s) {
    const VkResult r = real_vkAllocateDescriptorSets(d, i, s);
    GDK_TAPE(for (uint32_t k = 0; r == VK_SUCCESS && k < i->descriptorSetCount; ++k) t.sets[s[k]].clear())
    return r;
  }
  static VkResult VKAPI_CALL begin_list(VkCommandBuffer cb, const VkCommandBufferBeginInfo* i) { GDK_TAPE(t.lists[cb].clear()) return real_vkBeginCommandBuffer(cb, i); }
  static VkResult VKAPI_CALL submit(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) {
    GDK_TAPE({
      for (uint32_t k = 0; k < n; ++k) {
        t.sent.push_back(uint64_t(tSubmit) << 32);
        for (uint32_t c = 0; c < s[k].commandBufferCount; ++c) { auto& l = t.lists[s[k].pCommandBuffers[c]]; t.sent.insert(t.sent.end(), l.begin(), l.end()), l.clear(); }
      }
    })
    return real_vkQueueSubmit(q, n, s, f);
  }
  static VkResult VKAPI_CALL create_buffer(VkDevice d, const VkBufferCreateInfo* i, const VkAllocationCallbacks* a, VkBuffer* b) {
    const VkResult r = real_vkCreateBuffer(d, i, a, b);
    if (r == VK_SUCCESS && !(i->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT)) { std::lock_guard g(tape().m); tape().buffers[*b] = {VK_NULL_HANDLE, 0, i->size}; }
    return r;
  }
  static VkResult VKAPI_CALL bind_memory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize at) {
    { std::lock_guard g(tape().m); if (const auto it = tape().buffers.find(b); it != tape().buffers.end()) it->second.memory = m, it->second.at = at; }
    return real_vkBindBufferMemory(d, b, m, at);
  }
  static VkResult VKAPI_CALL map_memory(VkDevice d, VkDeviceMemory m, VkDeviceSize at, VkDeviceSize n, VkMemoryMapFlags f, void** p) {
    const VkResult r = real_vkMapMemory(d, m, at, n, f, p);
    if (r == VK_SUCCESS) { std::lock_guard g(tape().m); tape().maps[m] = static_cast<uint8_t*>(*p) - at; }
    return r;
  }
  static void VKAPI_CALL destroy_buffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks* a) {
    { std::lock_guard g(tape().m); tape().buffers.erase(b); }
    real_vkDestroyBuffer(d, b, a);
  }
#undef GDK_TAPE
  // Puts these in the place of the driver's in this program file's table of late imports. How many were found; before the first call into it.
  static size_t put_in() {
    const std::pair<const char*, std::pair<void**, void*>> ours[] = {
#define GDK_ONE(name, f) {#name, {reinterpret_cast<void**>(&real_##name), reinterpret_cast<void*>(&f)}}
        GDK_ONE(vkCmdBindPipeline, bind_pipeline), GDK_ONE(vkCmdBindDescriptorSets, bind_sets), GDK_ONE(vkCmdPushConstants, push), GDK_ONE(vkCmdDraw, draw), GDK_ONE(vkCmdDrawIndexed, draw_indexed),
        GDK_ONE(vkCmdDrawIndirect, draw_indirect), GDK_ONE(vkCmdDrawIndexedIndirect, draw_indexed_indirect), GDK_ONE(vkCmdDispatch, dispatch), GDK_ONE(vkCmdDispatchBase, dispatch_base),
        GDK_ONE(vkCmdDispatchIndirect, dispatch_indirect), GDK_ONE(vkCmdPipelineBarrier, barrier), GDK_ONE(vkCmdBeginRendering, begin_rendering), GDK_ONE(vkCmdEndRendering, end_rendering),
        GDK_ONE(vkCmdSetViewport, viewport), GDK_ONE(vkCmdSetScissor, scissor), GDK_ONE(vkCmdBindIndexBuffer, index_buffer), GDK_ONE(vkCmdSetStencilReference, stencil), GDK_ONE(vkCmdSetCullMode, cull),
        GDK_ONE(vkCmdSetFrontFace, front), GDK_ONE(vkCmdSetDepthBiasEnable, bias_on), GDK_ONE(vkCmdSetDepthBias, bias), GDK_ONE(vkCmdCopyBuffer, copy_buffer), GDK_ONE(vkCmdCopyImage, copy_image),
        GDK_ONE(vkCmdCopyBufferToImage, to_image), GDK_ONE(vkCmdCopyImageToBuffer, to_buffer), GDK_ONE(vkCmdFillBuffer, fill), GDK_ONE(vkCmdUpdateBuffer, update), GDK_ONE(vkCmdClearColorImage, clear_colour),
        GDK_ONE(vkCmdClearDepthStencilImage, clear_depth), GDK_ONE(vkCmdClearAttachments, clear_in), GDK_ONE(vkUpdateDescriptorSets, update_sets), GDK_ONE(vkAllocateDescriptorSets, allocate_sets),
        GDK_ONE(vkBeginCommandBuffer, begin_list), GDK_ONE(vkQueueSubmit, submit), GDK_ONE(vkCreateBuffer, create_buffer), GDK_ONE(vkBindBufferMemory, bind_memory), GDK_ONE(vkMapMemory, map_memory),
        GDK_ONE(vkDestroyBuffer, destroy_buffer)};
#undef GDK_ONE
    HMODULE self = nullptr;
    static const int here = 0;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&here), &self)) return 0;
    const auto* const base = reinterpret_cast<const uint8_t*>(self);
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    size_t found = 0;
    for (const auto* d = reinterpret_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(base + dir.VirtualAddress); dir.VirtualAddress && d->DllNameRVA; ++d) {
      if (_stricmp(reinterpret_cast<const char*>(base + d->DllNameRVA), "vulkan-1.dll")) continue;
      const HMODULE dll = LoadLibraryA("vulkan-1.dll");
      if (!dll) return 0;
      const auto* const names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + d->ImportNameTableRVA);
      auto** const slots = reinterpret_cast<void**>(const_cast<uint8_t*>(base) + d->ImportAddressTableRVA);
      for (size_t k = 0; names[k].u1.AddressOfData; ++k) {
        const char* const name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names[k].u1.AddressOfData)->Name;
        for (const auto& [n, f] : ours) {
          if (std::strcmp(n, name)) continue;
          *f.first = reinterpret_cast<void*>(GetProcAddress(dll, name));
          DWORD was = 0;
          if (!*f.first || !VirtualProtect(&slots[k], sizeof(void*), PAGE_READWRITE, &was)) continue;
          slots[k] = f.second, ++found;
        }
      }
    }
    return found == std::size(ours) ? found : 0;
  }
};
// The T# whose image has that view, as far as the draws' rows know (for the message).
std::string view_name(uint64_t view) {
  std::lock_guard g(g_compose_lock);
  std::string t;
  for (auto& [key, row] : g_seen_rows)
    for (uint32_t e = 0; e < row.n && !row.none; ++e)
      if (Tape::word(row.e[e].view) == view) { t += std::format(" T# {:x} {:x}{}", row.t[0], row.t[1], row.holds() ? "" : " (gone)"); break; }
  return t.empty() ? t : " =" + t;
}
// Where two tapes part: which order, and how many there are.
std::string tapes_apart(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b) {
  size_t i = 0, j = 0, n = 0;
  const auto name = [](uint64_t w) { const size_t k = size_t(w >> 32); return k < std::size(kTapeNames) ? kTapeNames[k] : "?"; };
  std::string before;
  while (i < a.size() && j < b.size()) {
    const size_t la = 1 + uint32_t(a[i]), lb = 1 + uint32_t(b[j]);
    if (la != lb || !std::equal(a.begin() + ptrdiff_t(i), a.begin() + ptrdiff_t(i + la), b.begin() + ptrdiff_t(j))) {
      std::string words;
      for (size_t k = 1, told = 0; k < std::min(la, lb) && told < 4; ++k) if (a[i + k] != b[j + k]) ++told, words += std::format(" [{}] {:x}{} / {:x}{}", k, a[i + k], view_name(a[i + k]), b[j + k], view_name(b[j + k]));
      return std::format("order {}: {} of {} words here, {} of {} there{} (behind {})", n, name(a[i]), la, name(b[j]), lb, words, before);
    }
    before = name(a[i]);
    i += la, j += lb, ++n;
  }
  return i == a.size() && j == b.size() ? std::string() : std::format("{} orders are alike, then one of them ends", n);
}
// ---- the made-up world --------------------------------------------------------------------------------------------------------------------------------
struct DrawWorld {
  static constexpr uint64_t kRoom = 48ull << 20, kTables = 0x20000, kConstants = 0x80000, kVertices = 0x100000, kArguments = 0x200000, kDrawArguments = 0x220000, kPictures = 0x400000, kSurfaces = 0x1000000;
  static constexpr uint32_t kViews = 192, kTextures = 48, kColours = 5, kDepths = 3;
  uint8_t* mem = nullptr;
  uint64_t base = 0;
  std::vector<uint8_t> as_it_was;  // below kPictures: what copies may write to
  ConsoleRootSignature root{};
  ConsoleHeap heap{};
  std::vector<std::unique_ptr<ConsolePipeline>> pipelines;
  struct Kind { ConsolePipeline* pso; bool mesh, vertices, depth; uint32_t targets; };
  std::vector<Kind> kinds, with_two, with_many;  // with_two: firsts_bench.inl; with_many: table_bench.inl
  uint32_t owns = 0, commons = 0;                // (table_bench.inl) lists take their first view out of so many, their second out of so many others; 0: out of all
  std::vector<std::unique_ptr<ConsoleResource>> resources;
  std::array<TargetRecord, kColours> rtv{};
  std::array<TargetRecord, kDepths> dsv{};
  std::unique_ptr<ConsoleHostWrapped> mesh_calls;
  std::array<std::unique_ptr<ConsoleHostWrapped>, 2> draw_calls;  // (2026-12-29) plain draws and indexed ones out of a buffer: 1,024 of each, 32 bytes apart, the second half never copied to
  ConsoleRootSignature copy_root{};         // (2026-12-29) two views, s[4:5] and s[6:7]: a program of the console's copies 256 bytes from one to the other
  std::unique_ptr<ConsolePipeline> copies_;
  uint32_t runs_of = 0, run = 0;            // behind so many draws so many dispatches (whose results no draw reads)
  bool computing = false;                   // lists have dispatches between the draws: they write constants, tables and numbers of groups the draws behind them read
  std::unique_ptr<ConsoleResource> arguments, draw_arguments;
  uint32_t plain_calls = 0;                 // of 100 plain draws so many come out of that buffer (list slot 61)
  uint64_t x = 0;
  bool by_the_clock = false;  // the last list asks for numbers of groups that the chip may still be writing: whether they are left to it hangs on how far it is, on one thread as on two
  uint32_t next(uint32_t n) { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return uint32_t(x >> 33) % n; }
  ConsoleResource* resource(uint64_t at, D3D12_RESOURCE_DIMENSION dim, uint32_t w, uint32_t h, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags) {
    auto& r = resources.emplace_back(std::make_unique<ConsoleResource>());
    r->header.vtbl = g_resource_table.data(), r->header.refs = 1, r->address = at;
    r->desc = {}, r->desc.Dimension = dim, r->desc.Width = w, r->desc.Height = h, r->desc.DepthOrArraySize = 1, r->desc.MipLevels = 1, r->desc.Format = f, r->desc.SampleDesc.Count = 1, r->desc.Flags = flags;
    if (dim == D3D12_RESOURCE_DIMENSION_TEXTURE2D) replay::note_title_resource(at, r->desc, 0);
    return r.get();
  }
  uint64_t view(uint32_t k) const { return base + kTables + uint64_t(k) * 512; }
  uint64_t constants(uint32_t k) const { return base + kConstants + uint64_t(k) * 256; }
  void fill() {  // tables, constants, vertices, indices, counts: another scene
    const auto v_sharp = [&](uint32_t* w, uint64_t at, uint32_t stride, uint32_t records) { w[0] = uint32_t(at), w[1] = uint32_t(at >> 32) | stride << 16, w[2] = records, w[3] = 0xFACu | 20u << 12; };
    for (uint32_t k = 0; k < kViews; ++k) {
      auto* const w = reinterpret_cast<uint32_t*>(mem + kTables + size_t(k) * 512);
      const uint64_t at = base + kPictures + uint64_t(next(kTextures)) * 0x10000;
      w[0] = uint32_t(at >> 8), w[1] = 56u << 20 | uint32_t(at >> 40) | 3u << 30, w[2] = 15u | 63u << 14, w[3] = 0xFACu | 9u << 28, w[4] = w[5] = w[6] = w[7] = 0;  // 64 x 64 texels of four bytes, in rows
      const uint64_t beside = base + kPictures + uint64_t((k * 7 + 3) % kTextures) * 0x10000;  // (2026-12-29) a second one at 0x100
      w[64] = uint32_t(beside >> 8), w[65] = 56u << 20 | uint32_t(beside >> 40) | 3u << 30, w[66] = 15u | 63u << 14, w[67] = 0xFACu | 9u << 28, w[68] = w[69] = w[70] = w[71] = 0;
      w[16] = next(3), w[17] = 0xFFFu << 12, w[18] = next(2) ? 5u << 20 | 1u << 26 : 1u << 26, w[19] = 0;  // a sampler
      v_sharp(w + 24, constants(next(kViews)), 0, 256), v_sharp(w + 32, constants(next(kViews)), 0, 256);
      auto* const f = reinterpret_cast<float*>(mem + kConstants + size_t(k) * 256);
      f[0] = 0.1f + float(next(80)) / 100, f[1] = 0.1f + float(next(80)) / 100, f[2] = float(next(160)) / 100 - 0.8f, f[3] = float(next(160)) / 100 - 0.8f;
      for (uint32_t q = 4; q < 64; ++q) f[q] = float(next(1000)) / 1000;
    }
    for (uint32_t k = 0; k < 8192; ++k) {  // {x, y, u, v}
      auto* const f = reinterpret_cast<float*>(mem + kVertices + size_t(k) * 16);
      f[0] = float(next(2000)) / 1000 - 1, f[1] = float(next(2000)) / 1000 - 1, f[2] = float(next(1000)) / 1000, f[3] = float(next(1000)) / 1000;
    }
    for (uint32_t k = 0; k < 32768; ++k) reinterpret_cast<uint16_t*>(mem + kVertices + 0x40000)[k] = uint16_t(next(1024)), reinterpret_cast<uint32_t*>(mem + kVertices + 0x60000)[k] = next(1024);
    for (uint32_t k = 0; k < 4096; ++k) {
      auto* const w = reinterpret_cast<uint32_t*>(mem + kArguments + size_t(k) * 16);
      w[0] = next(5) ? 1 + next(6) : 0, w[1] = w[2] = 1, w[3] = 0;
    }
    for (uint32_t k = 0; k < 2048; ++k) {  // vertices, instances (none in two of five), the first ones; behind 1,024 those with indices
      auto* const w = reinterpret_cast<uint32_t*>(mem + kDrawArguments + size_t(k) * 32);
      w[0] = 3 * (1 + next(12)), w[1] = next(5) < 2 ? 0 : 1 + next(2), w[2] = k < 1024 ? next(8) : next(64) * 3, w[3] = k < 1024 ? 0 : next(16), w[4] = 0;
    }
    as_it_was.assign(mem, mem + kPictures);
  }
  bool make(std::string& why) {
    mem = static_cast<uint8_t*>(xmem::gpu_alloc(kRoom, false));
    if (!mem) return why = "no memory", false;
    base = uint64_t(uintptr_t(mem));
    std::memset(mem, 0, size_t(kRoom));
    root.header.vtbl = g_root_table.data(), root.header.refs = 1, root.params_ok = true, root.id = 9001;
    root.params = {{1, 2}, {3, 2}, {3, 2}, {0, 1}}, root.requested_flags = {0x400u};  // two constants s[8:9], two views s[10:11] and s[12:13], a table s14, the heap's base s15
    heap.header.vtbl = g_heap_table.data(), heap.desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4096, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0}, heap.start = base + kTables;
    for (uint32_t k = 0; k < kTextures; ++k) {
      const uint64_t at = base + kPictures + uint64_t(k) * 0x10000;
      auto* const px = reinterpret_cast<uint32_t*>(at);
      for (uint32_t q = 0; q < 64 * 64; ++q) px[q] = 0xFF000000u | (q * (k + 3) * 0x9E3779u & 0xFFFFFF);
      resource(at, D3D12_RESOURCE_DIMENSION_TEXTURE2D, 64, 64, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE)->desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      replay::note_title_resource(at, resources.back()->desc, 0);
    }
    for (uint32_t k = 0; k < kColours; ++k) {
      const DXGI_FORMAT f = k == 1 || k == 3 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
      auto* const r = resource(base + kSurfaces + uint64_t(k) * 0x200000, D3D12_RESOURCE_DIMENSION_TEXTURE2D, 256, 128, f, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
      rtv[k] = {0x30565452u, uint32_t(f), r, r->address, 0, 0};
    }
    for (uint32_t k = 0; k < kDepths; ++k) {
      auto* const r = resource(base + kSurfaces + uint64_t(kColours + k) * 0x200000, D3D12_RESOURCE_DIMENSION_TEXTURE2D, 256, 128, DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
      dsv[k] = {0x30565344u, uint32_t(DXGI_FORMAT_D32_FLOAT), r, r->address, 0, 0};
    }
    // ---- programs, as the console has them: 36 bytes, then the words
    size_t code_at = 0;
    const auto code = [&](const std::vector<uint32_t>& words) {
      AcoBlobSpan s{mem + code_at, 0x24 + words.size() * 4};
      std::memcpy(mem + code_at + 0x24, words.data(), words.size() * 4), code_at = (code_at + s.bytes + 255) & ~size_t(255);
      return s;
    };
    // a corner by its number, its place out of the second view's constants; depth from the first root constant
    const auto by_number = code({0xF4080406, 0xFA000000,              // s_load_dwordx4 s[16:19], s[12:13], 0
                                 0xF4280508, 0xFA000000, 0x4A000002,  // s_buffer_load_dwordx4 s[20:23], s[16:19], 0; v0 += s2
                                 0x36020081, 0x2C040081, 0x36040481, 0x7E020D01, 0x7E040D02,  // v1, v2 = float(id & 1), float(id >> 1 & 1)
                                 0x100602F6, 0x100804F6, 0x060606F3, 0x060808F3,              // v3, v4 = 4 v1 - 1, 4 v2 - 1
                                 0x10060614, 0x10080815, 0x06060616, 0x06080817,              // v3 = v3 * s20 + s22, v4 = v4 * s21 + s23
                                 0x7E0A0208, 0x7E0C02F2,                                      // v5 = s8, v6 = 1.0
                                 0xF80008CF, 0x06050403, 0xF800020F, 0x06050201, 0xF800021F, 0x02010506, 0xBF810000});  // exp pos0, param0, param1
    // a corner out of the vertex buffer in slot 0
    const auto by_buffer = code({0xF4080400, 0xFA000000, 0x4A000002, 0xE0382000, 0x80040100,  // s_load_dwordx4 s[16:19], s[0:1], 0; v0 += s2; buffer_load_dwordx4 v[1:4], v0, s[16:19] idxen
                                 0x7E0A0208, 0x7E0C02F2, 0xF80008CF, 0x06050201, 0xF800020F, 0x06050403, 0xF800021F, 0x02010403, 0xBF810000});
    // a texture and a constant, both out of the first view
    const auto textured = code({0xC8080000, 0xC8090001, 0xC80C0100, 0xC80D0101,  // v2, v3 = attr0.xy
                                0xF40C0405, 0xFA000000, 0xF4080605, 0xFA000040,  // s_load_dwordx8 s[16:23], s[10:11], 0; s_load_dwordx4 s[24:27], s[10:11], 0x40
                                0xF4080705, 0xFA000060, 0xF420010E, 0xFA000000,  // s_load_dwordx4 s[28:31], s[10:11], 0x60; s_buffer_load_dword s4, s[28:31], 0
                                0xF0800F08, 0x00C40402, 0x7E100204,              // image_sample v[4:7], v[2:3], s[16:23], s[24:27]; v8 = s4
                                0xF800180F, 0x08060504, 0xBF810000});            // exp mrt0
    // ... and two textures, one laid over the other (2026-12-29)
    const auto both = code({0xC8080000, 0xC8090001, 0xC80C0100, 0xC80D0101, 0xF40C0405, 0xFA000000, 0xF40C0805, 0xFA000100, 0xF4080605, 0xFA000040,  // s_load_dwordx8 s[16:23], s[10:11], 0; s_load_dwordx8 s[32:39], s[10:11], 0x100
                            0xF4080705, 0xFA000060, 0xF420010E, 0xFA000000, 0xF0800F08, 0x00C40402, 0xF0800F08, 0x00C80902, 0x7E100204,             // image_sample v[4:7] and v[9:12]
                            0x06080909, 0x060A0B0A, 0x060C0D0B, 0xF800180F, 0x08060504, 0xBF810000});                                               // v4 += v9, v5 += v10, v6 += v11
    const auto plain = code({0xC8080000, 0xC8090001, 0xC80C0100, 0xC80D0101, 0x7E080209, 0x7E0A02F2, 0xF800180F, 0x05040302, 0xBF810000});  // attr0.xy, s9, 1
    const auto two = code({0xC8080000, 0xC8090001, 0xC80C0100, 0xC80D0101, 0xC8100400, 0xC8110401, 0x7E0A0209,  // attr0.xy, attr1.x, s9
                           0xF800000F, 0x05040302, 0xF800181F, 0x04050203, 0xBF810000});                        // exp mrt0, mrt1
    // a mesh program (that of selftest_vk.cpp, of the newer kind): 66 + group corners, 70 + 2 x group triangles; here on a small zigzag for each group
    const auto mesh = code({0xBEFE04C1, 0x7E140505, 0xD7650000, 0x000100C1, 0x938BFF03, 0x00040018, 0x900A870A, 0xD7660000, 0x000200C1, 0xD7460000, 0x04010C0B, 0x7E0A0280,
                            0x801CFF0A, 0x00000042, 0x8F1D810A, 0x801DFF1D, 0x00000046, 0x7DA8001C, 0xBF88000F,  // (s_cbranch_execz over the 15 words behind it)
                            0x7E100D00, 0x7E120C0A, 0x101010FF, 0x3C800000, 0x101212FF, 0x3E000000, 0x361A0081, 0x7E1A0D0D, 0x061212F3, 0x06121B09, 0x7E140210, 0x7E0C02F2, 0x7E160211, 0x7E180287, 0xBF800000,
                            0xBEFE04C1, 0x7DA8001D, 0xBF880003, 0x4A020081, 0x4A040082, 0x7E060300,
                            0xBEFE04C1, 0x7DA40080, 0xBF880003, 0x8F088C1D, 0x887C1C08, 0xBF900009, 0xBEFE04C1, 0xBF8A0000,
                            0x7D28001C, 0xBF880004, 0xF80008CF, 0x060A0908, 0xF800020F, 0x0C0B0908,
                            0xBF8CFF0F, 0xBEFE04C1, 0x7D28001D, 0xBF88000A, 0x801CC11C, 0x2606061C, 0x2602021C, 0x2604041C, 0xD76F0001, 0x040D1501, 0xD76F0002, 0x04052902, 0xF8000941, 0x80808002, 0xBF810000});
    constexpr uint32_t kReads = 0x62u, kWrites = 0x66u, kOff = 0x70u;  // DB_DEPTH_CONTROL: test (greater or equal: 6 << 4), write; none
    const auto pipeline = [&](const AcoBlobSpan* vs, const AcoBlobSpan* ps, const AcoBlobSpan* ms, uint32_t attributes, uint32_t db, uint32_t targets, uint32_t blend, uint32_t sides) {
      auto& c = *pipelines.emplace_back(std::make_unique<ConsolePipeline>());
      c.header.vtbl = g_pipeline_table.data(), c.header.refs = 1, c.id = 9000u + uint32_t(pipelines.size()), c.slot = 57, c.has_aco_graphics_prefix = true, c.root = &root;
      if (vs) c.aco_payloads[4] = *vs;
      if (ps) c.aco_payloads[2] = *ps;
      if (ms) c.aco_mesh = *ms;
      std::array<uint32_t, 99> w{};
      w[21] = 0xFFFF, w[22] = 2, w[23] = attributes, w[25] = 1, w[29] = 0x060201BC, w[30] = targets == 2 ? 0xFF : targets ? 0xF : 0, w[40] = 0x201A40 | sides, w[46] = db;
      for (uint32_t k = 52; k < 60; ++k) w[k] = blend;
      for (uint32_t k = 0; k < attributes; ++k) w[92 + k] = k;
      c.aco_packet = KeptWords(std::span<const uint32_t>(w));
      kinds.push_back({&c, ms != nullptr, vs == &by_buffer, db != kOff, targets});
    };
    constexpr uint32_t kBlend = 0x45010504u;  // on: source alpha, 1 - source alpha
    pipeline(&by_number, &textured, nullptr, 1, kWrites, 1, 0, 0), pipeline(&by_number, &textured, nullptr, 1, kReads, 1, kBlend, 0), pipeline(&by_buffer, &textured, nullptr, 1, kWrites, 1, 0, 0);
    pipeline(&by_number, &plain, nullptr, 1, kOff, 1, 0, 0), pipeline(&by_buffer, &plain, nullptr, 1, kWrites, 1, 0, 2), pipeline(&by_number, &two, nullptr, 2, kWrites, 2, 0, 0), pipeline(&by_buffer, &two, nullptr, 2, kReads, 2, 0, 0);
    pipeline(&by_number, nullptr, nullptr, 0, kWrites, 0, 0, 0), pipeline(&by_buffer, nullptr, nullptr, 0, kWrites, 0, 0, 0);
    pipeline(nullptr, &textured, &mesh, 1, kWrites, 1, 0, 0), pipeline(nullptr, &plain, &mesh, 1, kReads, 1, kBlend, 0), pipeline(nullptr, nullptr, &mesh, 0, kWrites, 0, 0, 0);
    // (2026-12-29) those with two textures: in no list before firsts_bench.inl, so that all others stay what they were, word for word
    pipeline(&by_number, &both, nullptr, 1, kWrites, 1, 0, 0), pipeline(nullptr, &both, &mesh, 1, kWrites, 1, 0, 0);
    with_two.assign(kinds.end() - 2, kinds.end()), kinds.resize(kinds.size() - 2);
    // (2026-12-29) two textures of the draw's own and 48 out of the table the second view stands in, all laid over each other: in no list before table_bench.inl
    std::vector<uint32_t> all = {0xC8080000, 0xC8090001, 0xC80C0100, 0xC80D0101, 0xF4080605, 0xFA000040, 0xF4080705, 0xFA000060, 0xF420010E, 0xFA000000, 0xF40C0405, 0xFA000000, 0xF0800F08, 0x00C40402};
    for (uint32_t k = 0; k < 49; ++k) {  // s_load_dwordx8 s[16:23], s[12:13] (the first: s[10:11]), ...; image_sample v[9:12]; v4 to v6 += v9 to v11
      const uint32_t more[] = {k ? 0xF40C0406u : 0xF40C0405u, 0xFA000000u | (k ? 0x80u + (k - 1) * 0x100u : 0x100u), 0xF0800F08, 0x00C40902, 0x06080909, 0x060A0B0A, 0x060C0D0B};
      all.insert(all.end(), std::begin(more), std::end(more));
    }
    all.insert(all.end(), {0x7E100204, 0xF800180F, 0x08060504, 0xBF810000});
    const auto many = code(all);
    pipeline(&by_number, &many, nullptr, 1, kWrites, 1, 0, 0), pipeline(nullptr, &many, &mesh, 1, kWrites, 1, 0, 0);
    // (2026-12-30, the review) ... and one more that is found at run time, as most materials of the title have them: v_mov_b32 v8, 0; v_readfirstlane_b32 s40, v8; s_load_dwordx8 s[16:23], s[10:11], s40; image_sample v[9:12]; v4 to v6 += v9 to v11
    all.resize(all.size() - 4), all.insert(all.end(), {0x7E100280, 0x7E500508, 0xF40C0405, 0x50000000, 0xF0800F08, 0x00C40902, 0x06080909, 0x060A0B0A, 0x060C0D0B, 0x7E100204, 0xF800180F, 0x08060504, 0xBF810000});
    const auto finds = code(all);
    pipeline(&by_number, &finds, nullptr, 1, kWrites, 1, 0, 0), pipeline(nullptr, &finds, &mesh, 1, kWrites, 1, 0, 0);
    with_many.assign(kinds.end() - 4, kinds.end()), kinds.resize(kinds.size() - 4);
    {
      copy_root.header.vtbl = g_root_table.data(), copy_root.header.refs = 1, copy_root.params_ok = true, copy_root.id = 9002, copy_root.params = {{3, 2}, {3, 2}};
      const auto words = code({0xBE880304, 0xBE890305, 0xBE8A03FF, 0x00000100, 0xBE8B03FF, 0x00014FAC,   // s[8:11]: 256 bytes at s[4:5]
                               0xBE8C0306, 0xBE8D0307, 0xBE8E03FF, 0x00000100, 0xBE8F03FF, 0x00014FAC,   // s[12:15]: ... at s[6:7]
                               0x34000082, 0xE0301000, 0x80020100, 0xBF8C0000, 0xE0701000, 0x80030100,  // v0 *= 4; buffer_load_dword v1, v0, s[8:11] offen; s_waitcnt; buffer_store_dword v1, v0, s[12:15] offen
                               0xBF810000});
      copies_ = std::make_unique<ConsolePipeline>();
      ConsolePipeline& c = *copies_;
      c.header.vtbl = g_pipeline_table.data(), c.header.refs = 1, c.id = 9100, c.slot = 67, c.has_state = true, c.root = &copy_root;
      c.state[3] = 64 | 1u << 16, c.state[4] = 1, c.state[5] = 0x000C0041, c.state[6] = 8u << 1 | 1u << 7;
      c.program = uint64_t(uintptr_t(words.data)) + 0x24, c.program_bytes = words.bytes - 0x24;
      uint64_t h = 0xcbf29ce484222325ull;
      for (uint64_t k = 0; k < c.program_bytes; ++k) h = (h ^ reinterpret_cast<const uint8_t*>(c.program)[k]) * 0x100000001b3ull;
      c.program_hash = h;
    }
    arguments = std::make_unique<ConsoleResource>();
    arguments->header.vtbl = g_resource_table.data(), arguments->header.refs = 1, arguments->address = base + kArguments, arguments->desc = {}, arguments->desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
    arguments->desc.Width = 65536, arguments->desc.Height = 1;
    mesh_calls = std::make_unique<ConsoleHostWrapped>();
    mesh_calls->header.vtbl = g_command_signature_table.data(), mesh_calls->header.refs = 1, mesh_calls->stride = 16, mesh_calls->desc.resize(sizeof(D3D12_INDIRECT_ARGUMENT_DESC));
    D3D12_INDIRECT_ARGUMENT_DESC a{};
    a.Type = D3D12_INDIRECT_ARGUMENT_TYPE(10);
    std::memcpy(mesh_calls->desc.data(), &a, sizeof a);
    draw_arguments = std::make_unique<ConsoleResource>();
    draw_arguments->header.vtbl = g_resource_table.data(), draw_arguments->header.refs = 1, draw_arguments->address = base + kDrawArguments, draw_arguments->desc = arguments->desc;
    for (uint32_t k = 0; k < 2; ++k) {
      auto& s = draw_calls[k] = std::make_unique<ConsoleHostWrapped>();
      s->header.vtbl = g_command_signature_table.data(), s->header.refs = 1, s->stride = 32, s->desc.resize(sizeof a), a.Type = D3D12_INDIRECT_ARGUMENT_TYPE(k);
      std::memcpy(s->desc.data(), &a, sizeof a);
    }
    fill();
    return true;
  }
  // A list: passes with draws, their state changed here and there. `copies`: the chip copies constants, tables and counts between the draws, and values are written. (Never out of a place that is copied to: until a
  // copy is seen to be done its source is read in its place, for the title may not touch that before.)
  // known: of 100 mesh calls so many come with their number of groups (the title's own numbers, or read here: half of all draws of the chase); the processor makes the room for them. mesh_share: of 100 draws of a pass
  // with one target or none so many are mesh calls; ~0: as it comes.
  // large: every other one of the known ones has some hundred groups (one or two pieces), so that a few of them fill the room and the batch is sent in the middle of the line.
  uint32_t known = 40, mesh_share = ~0u;
  bool large = false;
  bool ask_copied = true;  // a list with copies has calls whose numbers are read (slot 61) while the chip may still write them
  std::shared_ptr<const ListRecord> list(uint32_t draws, bool copies, bool every_kind) {
    auto r = std::make_shared<ListRecord>();
    by_the_clock = false;
    const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, std::span<const uint8_t> data = {}, uint32_t at = UINT32_MAX) {
      if (!data.empty()) at = uint32_t(r->pool.size()), r->pool.insert(r->pool.end(), data.begin(), data.end());
      r->commands.push_back({slot, at, a, b, c, d}), ++r->counts[slot], by_the_clock |= slot == 61 && (copies || computing);  // (behind a dispatch as behind a copy)
    };
    const auto bytes = [](const auto& v) { return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&v), sizeof v); };
    const uint64_t heaps[1] = {uint64_t(uintptr_t(&heap))};
    put(32, 1, 0, 0, 0, bytes(heaps)), put(34, uint64_t(uintptr_t(&root))), put(20, 4);
    const float black[8] = {0, 0, 0, 1};
    RecordedClearHeader clear{};
    std::memcpy(clear.color, black, sizeof clear.color);
    for (const auto& t : rtv) put(52, uint64_t(uintptr_t(&t)), 0, 0, 0, bytes(clear));
    for (const auto& t : dsv) put(51, uint64_t(uintptr_t(&t)), 3, 0, 0);
    const auto constant = [&] { const float z = 0.05f + float(next(900)) / 1000, w = float(next(1000)) / 1000; const std::array<float, 2> v{z, w}; put(40, 0, 2, 0, 0, bytes(v)); };
    const auto views = [&](bool both) { put(42, 1, view(next(owns ? owns : kViews))); if (both) put(42, 2, view(commons ? kViews / 2 + 2 * next(commons) : next(kViews)) + 0x80); };
    const Kind* kind = nullptr;
    uint32_t targets = 0;
    bool deep = false;
    const auto pass = [&] {
      targets = next(4) == 0 ? 0 : 1 + next(2), deep = !targets || next(5);
      std::array<uint64_t, 2> t{};
      const uint32_t first = next(kColours);
      for (uint32_t k = 0; k < targets; ++k) t[k] = uint64_t(uintptr_t(&rtv[(first + k) % kColours]));
      put(50, targets, 0, 0, deep ? uint64_t(uintptr_t(&dsv[next(kDepths)])) : 0, std::span(reinterpret_cast<const uint8_t*>(t.data()), size_t(targets) * 8));
      const bool part = !next(4);
      const D3D12_VIEWPORT v{part ? 64.0f : 0.0f, part ? 32.0f : 0.0f, part ? 128.0f : 256.0f, part ? 64.0f : 128.0f, 0.0f, 1.0f};
      const D3D12_RECT s{next(3) ? 0 : 16, 0, 256, next(3) ? 128 : 100};
      put(21, 1, 0, 0, 0, bytes(v)), put(22, 1, 0, 0, 0, bytes(s)), kind = nullptr;
    };
    pass(), constant(), views(true), put(36, 3, view(0));
    // Plain draws whose numbers have just been written by the chip, one of the two kinds of numbers from place `at` on: it still may write them, so they are left to it.
    const auto plain_calls_of = [&](bool with, uint32_t at) {
      std::vector<const Kind*> fits;
      for (const Kind& k : kinds) if (!k.mesh && k.targets == targets && (deep || !k.depth) && (k.vertices || !with)) fits.push_back(&k);
      if (fits.empty()) return 0u;
      kind = fits[next(uint32_t(fits.size()))], put(25, uint64_t(uintptr_t(kind->pso)));
      const VertexBufferView v{base + kVertices + uint64_t(next(64)) * 16, 0x8000, 16};
      const D3D12_INDEX_BUFFER_VIEW ib{base + kVertices + 0x40000 + uint64_t(next(256)) * 4, 0x4000, DXGI_FORMAT_R16_UINT};
      if (kind->vertices) put(48, 0, 1, 0, 0, bytes(v));
      if (with) put(47, 0, 0, 0, 0, bytes(ib));
      if (next(2)) put(12, 6, 1, 0);  // (so that something is in line)
      const uint32_t n = 1 + next(4);
      return put(61, uint64_t(uintptr_t(draw_calls[with].get())), n, uint64_t(uintptr_t(draw_arguments.get())), uint64_t(at + next(12)) * 32), n;
    };
    const bool asks = !copies || ask_copied;
    uint32_t made = 0, turn = 0, counted = ~0u;  // counted: where the chip has just been told to put numbers of groups
    if (computing) put(33, uint64_t(uintptr_t(&copy_root)));
    uint32_t ran_at = 0;
    if (runs_of) put(33, uint64_t(uintptr_t(&copy_root)));
    while (made < draws) {
      if (runs_of && made >= ran_at + runs_of) {
        ran_at = made, put(25, uint64_t(uintptr_t(copies_.get())));
        for (uint32_t n = 0; n < run; ++n) {
          if (n % 8 == 0) put(26, 0);
          put(43, 0, base + kArguments + uint64_t(1024 + next(1024)) * 16), put(43, 1, base + kArguments + uint64_t(2200 + n % 90 * 16) * 16), put(14, 1, 1, 1);
        }
        put(26, 0);
        if (kind) put(25, uint64_t(uintptr_t(kind->pso)));
        continue;
      }
      if (computing && !next(7)) {  // one to four dispatches, each behind the one before; and at once draws that read what they write
        put(25, uint64_t(uintptr_t(copies_.get())));
        for (uint32_t n = 1 + next(4); n--;) {
          const uint32_t which = next(plain_calls ? 4 : 3);
          uint64_t from = constants(kViews / 2 + next(kViews / 2)), to = constants(next(kViews / 2));
          uint32_t drawn = 0;
          if (which == 1) from = view(kViews / 2 + next(kViews / 2)), to = view(next(kViews / 2));
          if (which == 2) counted = next(1000), from = base + kArguments + uint64_t(1024 + next(1024)) * 16, to = base + kArguments + uint64_t(counted) * 16;
          if (which == 3) drawn = next(490) + next(2) * 1024, from = base + kDrawArguments + uint64_t(512 + drawn / 1024 * 1024 + next(490)) * 32, to = base + kDrawArguments + uint64_t(drawn) * 32;
          put(26, 0), put(43, 0, from), put(43, 1, to), put(14, 1, 1, 1);
          if (which == 3 && !n) {  // (behind the last of them: a draw's pipeline follows)
            put(26, 0), made += plain_calls_of(drawn >= 1024, drawn & ~7u);
            break;
          }
          if (which == 1) put(42, 1, to);
        }
        put(26, 0);
        if (kind) put(25, uint64_t(uintptr_t(kind->pso)));
        continue;
      }
      const uint32_t what = next(40);
      if (what == 0) pass();
      else if (what < 5) constant();
      else if (what < 10) views(next(2));
      else if (what == 10) put(24, next(4));
      else if (what == 11) put(26, 0);
      else if (what == 12) put(36, 3, view(next(4)));
      else if (what == 13 && next(2)) put(51, uint64_t(uintptr_t(&dsv[next(kDepths)])), 1, 0, 0);
      else if (what == 14 && next(2)) put(52, uint64_t(uintptr_t(&rtv[next(kColours)])), 0, 0, 0, bytes(clear));
      else if (what < 18 && copies) {
        const uint32_t which = next(plain_calls ? 6 : 4);
        if (which == 0) put(62, constants(next(kViews / 2)), constants(kViews / 2 + next(kViews / 2)), 64);                                       // constants
        else if (which == 1) put(62, view(next(kViews / 2)), view(kViews / 2 + next(kViews / 2)), 256);                                           // a table
        else if (which == 2) {
          counted = next(1000), put(62, base + kArguments + uint64_t(counted) * 16, base + kArguments + uint64_t(1024 + next(1024)) * 16, 256);  // numbers of groups
          // and at once a draw for the line, and calls that ask for these numbers beside it
          if (asks) for (const Kind& k : kinds) if (k.mesh && k.targets == targets && (deep || !k.depth)) {
            kind = &k, made += 2, put(25, uint64_t(uintptr_t(k.pso))), put(129, 2, 1, 1), put(61, uint64_t(uintptr_t(mesh_calls.get())), 1 + next(3), uint64_t(uintptr_t(arguments.get())), uint64_t(counted) * 16);
            break;
          }
        }
        else if (which > 3) {  // numbers of plain draws
          const uint32_t with = which == 5 ? 1024 : 0, to = next(490) + with;
          put(62, base + kDrawArguments + uint64_t(to) * 32, base + kDrawArguments + uint64_t(512 + next(490) + with) * 32, 512), made += plain_calls_of(with != 0, to);
        }
        else put(72, base + kArguments + 0xF000 + uint64_t(next(64)) * 8, next(1000), 0, 0);                                                       // a value
      } else if (what < 25 || !kind) {
        std::vector<const Kind*> fits;
        const bool meshes = mesh_share != ~0u && next(100) < mesh_share;
        for (const Kind& k : kinds) if (k.targets == targets && (deep || !k.depth) && (mesh_share == ~0u || targets == 2 || k.mesh == meshes)) fits.push_back(&k);
        kind = fits.empty() ? nullptr : every_kind ? fits[turn++ % fits.size()] : fits[next(uint32_t(fits.size()))];
        if (!kind) { pass(); continue; }
        put(25, uint64_t(uintptr_t(kind->pso)));
      } else {
        ++made;
        if (kind->mesh) {
          if (!every_kind && next(100) < known) {  // the title's own numbers: the processor makes the room
            put(129, large && next(2) ? 300 + next(700) : 1 + next(3), 1, 1);
            continue;
          }
          const uint32_t at = next(1024), way = next(every_kind ? 3 : 8);
          if (way == 0 && every_kind) put(129, 1 + next(3), 1, 1);
          else if (way < 5 && !every_kind && asks && (way == 1 || counted != ~0u))  // (what the chip still writes is left to it: MeshCounts)
            put(61, uint64_t(uintptr_t(mesh_calls.get())), 1 + next(3), uint64_t(uintptr_t(arguments.get())), uint64_t(counted != ~0u ? counted + next(12) : at) * 16);
          else put(129, uint64_t(MeshCounts::kPlaced) | uint64_t(8) << 32, 1, 1, base + kArguments + uint64_t(at) * 16, {}, kGpuGroups);
          continue;
        }
        if (kind->vertices) {
          const VertexBufferView v{base + kVertices + uint64_t(next(64)) * 16, 0x8000, 16};
          put(48, 0, 1, 0, 0, bytes(v));
        }
        if (plain_calls && next(100) < plain_calls) {  // (2026-12-29) their numbers lie in memory: read here, or left to the chip while it may still write them
          const bool with = kind->vertices && next(2);
          if (with) {
            const D3D12_INDEX_BUFFER_VIEW ib{base + kVertices + 0x40000 + uint64_t(next(256)) * 4, 0x4000, DXGI_FORMAT_R16_UINT};
            put(47, 0, 0, 0, 0, bytes(ib));
          }
          put(61, uint64_t(uintptr_t(draw_calls[with].get())), 1 + next(4), uint64_t(uintptr_t(draw_arguments.get())), uint64_t(next(500) + (with ? 1024 : 0)) * 32);
          continue;
        }
        const uint32_t count = 3 * (1 + next(12)), instances = next(6) ? 1 : 1 + next(3);
        if (kind->vertices && next(2)) {
          const bool wide = next(2);
          const D3D12_INDEX_BUFFER_VIEW ib{base + kVertices + (wide ? 0x60000 : 0x40000) + uint64_t(next(256)) * 4, 0x4000, wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT};
          put(47, 0, 0, 0, 0, bytes(ib)), put(13, count, instances, next(64) * 3, next(16));
        } else if (!next(12)) put(20, 5), put(12, count + 1, 1, 0), put(20, 4);  // a strip
        else put(12, count, instances, next(8));
      }
    }
    return r;
  }
  // The draws of a recorded picture (framecap_<n>/index.txt: GDK_FRAME_CAPTURE_*) with the programs and the memory made up here: which pipeline follows which, into which surfaces, with how many vertices, and which
  // of its user words are others than those of the draw before. About 250 draws a list, the title's own number.
  std::vector<std::shared_ptr<const ListRecord>> recorded(const std::string& path) {
    std::vector<std::shared_ptr<const ListRecord>> all;
    std::FILE* const f = std::fopen(path.c_str(), "rb");
    if (!f) return all;
    std::shared_ptr<ListRecord> r;
    const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, std::span<const uint8_t> data = {}, uint32_t at = UINT32_MAX) {
      if (!data.empty()) at = uint32_t(r->pool.size()), r->pool.insert(r->pool.end(), data.begin(), data.end());
      r->commands.push_back({slot, at, a, b, c, d}), ++r->counts[slot];
    };
    const auto bytes = [](const auto& v) { return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&v), sizeof v); };
    std::vector<char> line(1 << 16);
    std::array<uint64_t, 3> was{};
    std::array<uint32_t, 16> user_was{};
    uint32_t pso_was = 0, in_list = 0;
    while (std::fgets(line.data(), int(line.size()), f)) {
      if (!std::strstr(line.data(), " EXECUTED ")) continue;
      const auto after = [&](const char* what) { const char* const p = std::strstr(line.data(), what); return p ? p + std::strlen(what) : nullptr; };
      const char *const pso = after("pso "), *const target = after("target 0x"), *const depth = after(" depth 0x"), *const numbers = after(" [");
      if (!pso || !target) continue;
      const char* n = std::strstr(line.data(), " x ");
      while (n && n > line.data() && n[-1] != '[') --n;
      std::array<uint32_t, 16> user{};
      uint32_t count = 3, instances = 1;
      if (n && std::sscanf(n, "%u x %u user", &count, &instances) == 2 && numbers) {
        const char* u = std::strstr(n, "user ");
        char* end = nullptr;
        if (u) { u += 5; for (uint32_t& w : user) w = uint32_t(std::strtoul(u, &end, 16)), u = end; }
      }
      const uint32_t id = uint32_t(std::strtoul(pso, nullptr, 10));
      const uint64_t colour = std::strtoull(target, nullptr, 16), deep = depth ? std::strtoull(depth, nullptr, 16) : 0;
      const uint32_t targets = colour & 1 ? 0 : std::strstr(line.data(), " mrt ") ? 2 : 1;
      if (!targets && !deep) continue;
      const std::array<uint64_t, 3> now{colour, deep, targets};
      if (!r || (in_list >= 250 && now != was)) {
        r = std::make_shared<ListRecord>(), all.push_back(r), in_list = 0;
        const uint64_t heaps[1] = {uint64_t(uintptr_t(&heap))};
        put(32, 1, 0, 0, 0, bytes(heaps)), put(34, uint64_t(uintptr_t(&root))), put(20, 4), put(36, 3, view(0));
        RecordedClearHeader clear{};
        for (const auto& t : rtv) put(52, uint64_t(uintptr_t(&t)), 0, 0, 0, bytes(clear));
        for (const auto& t : dsv) put(51, uint64_t(uintptr_t(&t)), 3, 0, 0);
        was = {}, pso_was = 0, user_was = {};
      }
      if (now != was) {
        std::array<uint64_t, 2> t{};
        for (uint32_t k = 0; k < targets; ++k) t[k] = uint64_t(uintptr_t(&rtv[((colour >> 16) + k) % kColours]));
        put(50, targets, 0, 0, deep ? uint64_t(uintptr_t(&dsv[(deep >> 16) % kDepths])) : 0, std::span(reinterpret_cast<const uint8_t*>(t.data()), size_t(targets) * 8));
        const D3D12_VIEWPORT v{0, 0, 256, 128, 0, 1};
        const D3D12_RECT s{0, 0, 256, 128};
        put(21, 1, 0, 0, 0, bytes(v)), put(22, 1, 0, 0, 0, bytes(s)), was = now, pso_was = 0;
      }
      const bool placed = count % (lifter::gfx10::kMeshPrims * 3) == 0;
      std::vector<const Kind*> fits;
      for (const Kind& k : kinds) if (k.targets == targets && (deep || !k.depth) && k.mesh == placed) fits.push_back(&k);
      if (fits.empty()) for (const Kind& k : kinds) if (k.targets == targets && (deep || !k.depth)) fits.push_back(&k);
      if (fits.empty()) continue;
      const Kind& kind = *fits[id % fits.size()];
      if (id != pso_was) put(25, uint64_t(uintptr_t(kind.pso))), pso_was = id;
      const auto part = [&](uint32_t from, uint32_t to) { uint32_t h = 2166136261u; for (uint32_t k = from; k < to; ++k) h = (h ^ user[k]) * 16777619u; return h ^ h >> 15; };
      if (user != user_was) {
        const std::array<float, 2> v{0.05f + float(part(8, 16) % 900) / 1000, float(part(8, 10) % 1000) / 1000};
        put(40, 0, 2, 0, 0, bytes(v)), put(42, 1, view(part(9, 11) % kViews)), put(42, 2, view(part(11, 13) % kViews) + 0x80), user_was = user;
      }
      ++in_list;
      if (kind.mesh && part(8, 16) % 100 < 55) put(129, std::clamp(count / (lifter::gfx10::kMeshPrims * 3), 1u, 16u), 1, 1);  // (its number known here: as many as in the chase)
      else if (kind.mesh) put(129, uint64_t(MeshCounts::kPlaced) | uint64_t(8) << 32, 1, 1, base + kArguments + uint64_t(part(8, 12) % 1024) * 16, {}, kGpuGroups);
      else {
        const VertexBufferView v{base + kVertices + uint64_t(part(8, 16) % 64) * 16, 0x8000, 16};
        if (kind.vertices) put(48, 0, 1, 0, 0, bytes(v));
        put(12, 3 * (1 + count / 3 % 12), std::min(instances ? instances : 1u, 3u), part(12, 16) % 8);
      }
    }
    std::fclose(f);
    return all;
  }
};
// ---- the comparison --------------------------------------------------------------------------------------------------------------------------------------
void split_bench_alone(const std::function<void(bool, const std::string&)>& check) {
  namespace vc = vkhost::compute;
  const auto number = [](const char* name, uint64_t usual) { const char* v = std::getenv(name); return v && *v ? std::strtoull(v, nullptr, 0) : usual; };
  const uint64_t rounds = number("GDK_SPLIT_ROUNDS", 1000);
  DrawWorld w;
  w.x = number("GDK_SPLIT_SEED", 20261229) * 0x9E3779B97F4A7C15ull | 1;
  std::string why;
  check(w.make(why), "whole draws: a world to draw: " + why);
  if (!w.mem) return;
  uint64_t submission = 100000;
  struct Pictures {
    std::vector<std::vector<uint8_t>> colour;
    std::vector<std::vector<float>> depth;
    bool operator==(const Pictures&) const = default;
  };
  const auto over = [&] {
    replay::flush_compute();
    std::lock_guard g(g_compose_lock);
    flush_fast_batch_locked(), complete_inflight_locked();
  };
  const auto pictures = [&] {
    Pictures p;
    std::string e;
    std::lock_guard g(g_compose_lock);
    for (const auto& t : w.rtv) {
      const auto it = g_compose.find(t.address);
      auto& px = p.colour.emplace_back();
      if (it == g_compose.end() || !it->second->image.image) continue;
      px.resize(it->second->image.bytes());
      if (!vc::download(it->second->image, px, &e)) px.clear();
    }
    for (const auto& t : w.dsv) {
      const auto it = g_depth.find(t.address);
      auto& px = p.depth.emplace_back();
      if (it == g_depth.end() || !it->second->image.image) continue;
      px.resize(size_t(it->second->image.width) * it->second->image.height);
      if (!vc::download_depth(it->second->image, px, &e)) px.clear();
    }
    return p;
  };
  std::unordered_map<uint32_t, uint32_t> finds;  // MeshSpace::finds with all programs
  struct Came { std::vector<uint64_t> tape; Pictures pictures; uint64_t orders = 0, draws = 0, notes = 0; double ms = 0; };
  const auto noted = [] {  // how often numbers of calls have been written down, read here or counted by the chip
    std::lock_guard g(g_compose_lock);
    uint64_t n = 0;
    for (const auto& [k, r] : g_mesh_counts.rows) n += r.notes;
    return n;
  };
  const auto play = [&](const std::shared_ptr<const ListRecord>& r, int split_way, bool copies, bool tell_all, uint32_t refuse = 0) {
    Came c;
    over();
    if (refuse || !finds.empty()) {  // (what a refusal leaves behind goes again: every replay begins alike, those of the lists behind it, too)
      std::lock_guard g(g_compose_lock);
      g_mesh_space.turned.clear();
      if (finds.empty()) finds = g_mesh_space.finds;
      g_mesh_space.finds = finds;
    }
    split::g_refuse = refuse, split::g_number = 0;
    std::memcpy(w.mem, w.as_it_was.data(), w.as_it_was.size());
    std::string e;
    if (copies) check(replay::send_for_test(w.mem + DrawWorld::kArguments + 0xF800, 64, false, 6000, e), "whole draws: something of the chip's runs before them: " + e);  // (else copies are the processor's: nothing to come behind)
    ahead::walk_later({r}), prepare::drain();
    split::g_forced = split_way;
    vkhost::recorder::drain(vkhost::recorder::Why::asked);  // (what was sent off so far does not belong to this replay)
    const uint64_t notes_before = tell_all ? noted() : 0;
    if (tell_all) tape().begin();
    {
      std::lock_guard order(g_replay_lock);
      const auto begun = std::chrono::steady_clock::now();
      replay_list(*r, ++submission, 0);
      c.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count();
    }
    over();
    vkhost::recorder::drain(vkhost::recorder::Why::asked);
    if (tell_all) c.orders = tape().orders, c.draws = tape().draws, c.tape = tape().end();
    split::g_forced = 0, split::g_refuse = 0;
    if (tell_all) c.pictures = pictures(), c.notes = noted() - notes_before;
    return c;
  };
  // The world may have changed by itself since the one thread's tape was taken (an image of a texture is another one after a while): what one thread does right behind it counts as well.
  uint64_t moved = 0;
  const auto as_now = [&](const std::shared_ptr<const ListRecord>& r, bool copies, uint32_t refuse, const std::vector<uint64_t>& two) {
    for (int k = 0; k < 2; ++k) if (play(r, 0, copies, true, refuse).tape == two) return ++moved, true;
    return false;
  };
  t_replay_thread = true;  // (as the thread that replays)
  const auto mesh_sent = [] { std::lock_guard g(g_compose_lock); return g_mesh_space.sent; };
  // Until every pipeline's forms are there and its draws are prepared the quick way.
  const auto t0 = std::chrono::steady_clock::now();
  size_t quick = 0;
  for (int k = 0; k < 400 && quick < w.kinds.size(); ++k) {
    play(w.list(120, false, true), 0, false, false);
    quick = 0;
    for (const auto& x : w.kinds) {
      std::lock_guard g(g_compose_lock);
      quick += lean_draw_quick(x.pso->id) && lean_draw_pso(x.pso->id).facts.load() && (!x.mesh || g_mesh_space.finds.contains(x.pso->id));
    }
    if (quick < w.kinds.size()) Sleep(50);
  }
  std::string slow;
  for (const auto& x : w.kinds) if (!lean_draw_quick(x.pso->id) || !lean_draw_pso(x.pso->id).facts.load() || (x.mesh && !g_mesh_space.finds.contains(x.pso->id))) slow += std::format(" {}{} ({})", x.pso->id, x.mesh ? " mesh" : "", lean_draw_pso(x.pso->id).refused);
  check(slow.empty(), "whole draws: every program has its fast form:" + slow);
  std::printf("  whole draws: %zu pipelines ready after %.1f s\n", quick, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  if (!slow.empty()) return;
  {  // ... and the form of the dispatches between them: 256 bytes from one place to another, and only these
    const auto t1 = std::chrono::steady_clock::now();
    auto r = std::make_shared<ListRecord>();
    const auto put = [&](uint32_t slot, uint64_t a, uint64_t b = 0, uint64_t c = 0) { r->commands.push_back({slot, UINT32_MAX, a, b, c, 0}), ++r->counts[slot]; };
    put(33, uint64_t(uintptr_t(&w.copy_root))), put(25, uint64_t(uintptr_t(w.copies_.get()))), put(43, 0, w.constants(150)), put(43, 1, w.constants(3)), put(14, 1, 1, 1);
    const uint8_t *const from = w.mem + (w.constants(150) - w.base), *const to = w.mem + (w.constants(3) - w.base), *const beside = w.mem + (w.constants(4) - w.base);
    bool copied = false;
    for (int k = 0; k < 400 && !copied; ++k) {
      play(r, 0, false, false), copied = !std::memcmp(to, from, 256);
      if (!copied) Sleep(50);
    }
    check(copied && !std::memcmp(beside, w.as_it_was.data() + (w.constants(4) - w.base), 256), "whole draws: a dispatch between them copies 256 bytes, and only these");
    std::printf("  whole draws: the dispatches' program ready after %.1f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count());
    if (!copied) return;
  }
#include "hle/d3d12x/left_early_test.inl"
  uint64_t compared = 0;  // replays whose words count
  uint64_t full = 0, known_lists = 0;  // batches sent on two threads because the room for mesh output was full; replays of lists with mesh calls of known numbers
  uint64_t computed = 0, replays = 0, other = 0, other_picture = 0, unlike = 0, unlike_picture = 0, orders = 0, draws = 0, empty = 0;
  std::string first_other, first_unlike;
  uint64_t notes_all = 0, notes_other = 0;  // numbers of calls written down in the lists none of whose draws is sent back; replays in which they were not as many as on one thread
  uint32_t wrongly_told = 0;
  const auto before = split::line().tally;
  const uint64_t given_before = split::line().given.load();
  const split::More more_before = split::g_went_more;
  const uint64_t asked_before = split::g_counted.asked;
  const auto from = std::chrono::steady_clock::now();
  const replay::VerdictLooks looks_before = replay::verdict_looks(1);  // (every dispatch's kept verdict is compared)
  while (replays < rounds) {
    if (!(replays % 200)) w.fill();
    // The kinds of lists take turns, so that however few there are none is missing: every third with copies (half of these with calls that ask for what was copied), mesh calls with known numbers, large ones.
    const uint64_t turn = replays / 25;
    const bool copies = turn % 3 == 2;
    w.ask_copied = turn / 3 % 2 == 0, w.large = !copies && turn % 4 == 1;
    w.known = w.large ? 60 : copies ? turn % 2 ? 0 : 50 : uint32_t(turn % 4) * 30;
    w.plain_calls = turn / 2 % 2 ? 40 : 0;  // every other two with plain draws out of a buffer
    w.computing = turn % 5 > 2, computed += w.computing ? 25 : 0;  // two of five lists: with dispatches between the draws, which write what the draws behind them read
    const auto r = w.list(20 + w.next(100), copies, false);
    // (split_draws.inl: refused_for_test) one list in three: draws that are sent back to be prepared in full; one in three: these, and mesh calls that cannot have their place. Then the rest of a call's
    // groups is drawn behind its pass by one thread and behind the call by two: the pictures count, not the words.
    const uint32_t trouble = uint32_t(turn / 3 % 3), refuse = trouble ? trouble << 16 | (2 + w.next(20)) : 0;
    const bool words = trouble < 2 && !w.by_the_clock;
    compared += words ? 25 : 0;
    for (int k = 0; k < 2; ++k) play(r, 0, copies, false, refuse);  // (what it needs for the first time comes about)
    split::went();
    const Came one = play(r, 0, copies, true, refuse), again = play(r, 0, copies, true, refuse);
    wrongly_told += split::went();  // (what TURNS goes by: whether a picture had the line)
    empty += one.draws < 5 || one.pictures.colour.empty() || one.pictures.colour[0].empty();
    // the same way twice: what differs then is no difference of the ways
    if (words && one.tape != again.tape && !as_now(r, copies, refuse, again.tape) && ++unlike && first_unlike.empty()) first_unlike = std::format("list {}, {}: {}", replays, copies ? "with copies" : "without", tapes_apart(one.tape, again.tape));
    unlike_picture += !(one.pictures == again.pictures);
    for (int k = 0; k < 25 && replays < rounds; ++k, ++replays) {
      split::g_jitter = k % 5 == 0 ? 0 : 1u << (4 + 2 * (k % 5));
      split::g_look = k % 4 == 3 ? 0 : -1;  // (every fourth time the second thread reads all of what was prepared itself)
      const uint64_t sent = mesh_sent();
      const Came two = play(r, 1, copies, true, refuse);
      split::g_jitter = 0, split::g_look = -1, wrongly_told += split::went() == split::counting();
      full += std::max(mesh_sent(), sent) - sent, known_lists += w.known != 0;
      orders += two.orders, draws += two.draws;
      if (words && two.tape != one.tape && !as_now(r, copies, refuse, two.tape) && ++other && first_other.empty()) first_other = std::format("list {}, replay {}, {}: {}", replays / 25, k, copies ? "with copies" : "without", tapes_apart(one.tape, two.tape));
      other_picture += !(two.pictures == one.pictures);
      if (!trouble) notes_all += one.notes, notes_other += two.notes != one.notes;
    }
  }
  const auto& t = split::line().tally;
  const uint64_t given = split::line().given.load() - given_before, second = t.second - before.second, giver = t.giver - before.giver, mended = t.mended - before.mended;
  std::printf("  whole draws: %llu replays of lists on two threads in %.1f s: %llu orders to the driver, %llu draws; %llu draws of the title's given, %llu played by the second thread, %llu by the first, %llu mended; words compared in %llu replays, pictures in all; %llu tapes as one thread's just behind them; mesh calls with known numbers in %llu replays, %llu calls looked at beside the line whose numbers only the chip knew; %llu batches sent because the room for mesh output was full\n",
              (unsigned long long)replays, std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(), (unsigned long long)orders, (unsigned long long)draws, (unsigned long long)given, (unsigned long long)second,
              (unsigned long long)giver, (unsigned long long)mended, (unsigned long long)std::min(compared, replays), (unsigned long long)moved, (unsigned long long)known_lists, (unsigned long long)split::g_calls_beside, (unsigned long long)full);
  w.computing = false, w.plain_calls = 0;
  const replay::VerdictLooks looks = replay::verdict_looks(1024);
  check(looks.other == looks_before.other && (!replay::dispatch_quick() || looks.looked > looks_before.looked + replays || replays < 200),
        std::format("whole draws: of {} dispatches with a kept verdict {} would have another one now", looks.looked - looks_before.looked, looks.other - looks_before.other));
  check(!empty, std::format("whole draws: {} lists drew next to nothing", empty));
  check(!wrongly_told, std::format("whole draws: {} times it was told wrongly whether a picture had a second thread", wrongly_told));
  check(computed > replays / 4 || replays < 200, std::format("whole draws: {} of {} replays had dispatches between the draws", computed, replays));
  check(!unlike && !unlike_picture, std::format("whole draws: one thread, the same list twice: {} tapes and {} pictures differ; {}", unlike, unlike_picture, first_unlike));
  check(!other && !other_picture, std::format("whole draws: two threads against one: {} of {} tapes and {} of {} pictures differ; {}", other, compared, other_picture, replays, first_other));
  check(!notes_other && (notes_all > replays || replays < 200), std::format("whole draws: numbers of calls written down {} times, in {} replays not as often on two threads as on one", notes_all, notes_other));
  check(split::g_calls_beside > replays / 200 || replays < 200, std::format("whole draws: {} mesh calls whose numbers only the chip knew, looked at while draws were in line", split::g_calls_beside));
  const split::More& m = split::g_went_more;
  std::printf("  whole draws: %llu plain draws went into the line with numbers only the chip had (%llu sent back for them), %llu worked out again on the spot; %llu calls only looked at and %llu numbers written down behind the line\n", (unsigned long long)(m.args - more_before.args), (unsigned long long)(split::g_counted.asked - asked_before),
              (unsigned long long)(m.again - more_before.again), (unsigned long long)(m.looks - more_before.looks), (unsigned long long)(m.notes - more_before.notes));
  check((m.args - more_before.args > replays / 20 && m.again - more_before.again > replays / 5 && m.looks - more_before.looks > replays / 200 && m.notes - more_before.notes > replays) || replays < 600 || !split::more(),
        std::format("whole draws: GDK_SPLIT_MORE: {} draws by the chip's numbers, {} worked out again, {} looks, {} notes", m.args - more_before.args, m.again - more_before.again, m.looks - more_before.looks, m.notes - more_before.notes));
  check(split::g_counted.asked - asked_before > replays / 40 || replays < 600 || !split::more(), std::format("whole draws: {} draws by the chip's numbers sent back for them", split::g_counted.asked - asked_before));
  check(mended > replays / 10 || replays < 200, std::format("whole draws: {} draws sent back were mended", mended));
  check(compared > replays / 5 || replays < 200, std::format("whole draws: words compared in {} of {} replays", compared, replays));
  check(full > replays / 50 || replays < 200, std::format("whole draws: the room for mesh output was full {} times", full));
  check(given > replays * 10 && second > given / 10, std::format("whole draws: {} draws given in {} lists, {} of them played by the second thread", given, replays, second));
  if (const char* const paths = std::getenv("GDK_SPLIT_RECORDED"); paths && *paths) {  // the index files of recorded pictures, a ';' between them
    std::string left = paths;
    while (!left.empty()) {
      const size_t cut = std::min(left.find(';'), left.size());
      const std::string path = left.substr(0, cut);
      left.erase(0, cut + 1);
      const auto lists = w.recorded(path);
      uint64_t tapes = 0, shots = 0, n = 0, same_way = 0;
      std::string where;
      for (const auto& r : lists) {
        for (int k = 0; k < 2; ++k) play(r, 0, false, false);
        const Came one = play(r, 0, false, true), again = play(r, 0, false, true);
        same_way += (one.tape != again.tape && !as_now(r, false, 0, again.tape)) || !(one.pictures == again.pictures), n += one.draws;
        for (int k = 0; k < 4; ++k) {
          split::g_jitter = k ? 16u << 2 * k : 0;
          const Came two = play(r, 1, false, true);
          split::g_jitter = 0;
          if (two.tape != one.tape && !as_now(r, false, 0, two.tape) && ++tapes && where.empty()) where = tapes_apart(one.tape, two.tape);
          shots += !(two.pictures == one.pictures);
        }
      }
      check(!lists.empty() && !same_way && !tapes && !shots, std::format("whole draws: the draws of {}, {} lists: {} differ on one thread, {} tapes and {} pictures on two; {}", path, lists.size(), same_way, tapes, shots, where));
      std::printf("  whole draws: %s: %zu lists, %llu draws to the driver: %llu tapes and %llu pictures of %zu replays on two threads differ\n", path.c_str(), lists.size(), (unsigned long long)n, (unsigned long long)tapes,
                  (unsigned long long)shots, lists.size() * 4);
    }
  }
#include "hle/d3d12x/firsts_bench.inl"
#include "hle/d3d12x/table_bench.inl"
  w.large = false;
  if (!see_box::mode()) {  // (the merge) what GDK_PLAY_SEE_BOX wants to know of a draw (see_box::t_box) goes along with it: every draw asked for its samples, on one thread and on two; the pictures as without
    auto kept = std::exchange(see_box::holder(), std::make_unique<see_box::State>());
    std::array<uint64_t, 2> answers{}, samples{};
    uint64_t differ = 0, all = 0;
    for (uint32_t k = 0; k < 6; ++k) {
      w.known = 40;
      const auto r = w.list(100, false, false);
      for (int n = 0; n < 2; ++n) play(r, 0, false, false);
      const Came none = play(r, 0, false, true);
      all += none.draws;
      for (const int way : {0, 1}) {
        const auto& t = see_box::state().truth[size_t(see_box::Said::outside)];
        const uint64_t had = t.draws, had_samples = t.samples;
        vc::Batch::count_seen(3), see_box::t_box.ask = true;
        const Came asked = play(r, way, false, true);
        vc::Batch::count_seen(0), see_box::t_box = {};
        answers[way] += t.draws - had, samples[way] += t.samples - had_samples, differ += !(asked.pictures == none.pictures);
      }
    }
    see_box::holder() = std::move(kept);
    std::printf("  whole draws: every draw asked for its samples: %llu and %llu answers of %llu draws to the driver, %llu and %llu samples\n", (unsigned long long)answers[0], (unsigned long long)answers[1], (unsigned long long)all, (unsigned long long)samples[0], (unsigned long long)samples[1]);
    check(!differ && answers[0] > 300 && answers[0] == answers[1] && samples[0] && samples[0] == samples[1],
          std::format("whole draws: every draw asked for its samples, on one thread and on two: {} pictures differ, {} and {} answers, {} and {} samples", differ, answers[0], answers[1], samples[0], samples[1]));
  }
  {  // how long the first thread is at a list of 3,000 draws. (All of it lies in the processor's own memory here: the game's draws cost three times as much)
    const auto r = w.list(3000, false, false);
    play(r, 0, false, false), play(r, 1, false, false);
    std::array<double, 2> best{1e9, 1e9}, sum{};
    for (int k = 0; k < 12; ++k) for (const int way : {0, 1}) { const double ms = play(r, way, false, false).ms; best[way] = std::min(best[way], ms), sum[way] += ms / 12; }
    std::printf("  whole draws: a list of 3,000: %.1f ms on one thread (best %.1f), %.1f on two (best %.1f)\n", sum[0], best[0], sum[1], best[1]);
    // The same with draws as dear as the game's (exec402: 8 to 11 us ahead of execute_draw_fast, 33 to 38 in it), and with its mixes of mesh calls: what goes into the line, and what that is worth.
    split::g_dear[0] = 7000, split::g_dear[1] = 28000;
    for (const auto& [what, meshes, known] : {std::tuple{"no number known", 90u, 0u}, std::tuple{"as at 1,200 to 2,000 draws a picture", 80u, 41u}, std::tuple{"as at 2,000 to 3,000", 85u, 53u}, std::tuple{"as at 3,000 to 4,000", 90u, 63u}, std::tuple{"as over 4,000", 95u, 76u}}) {
      w.mesh_share = meshes, w.known = known;
      const auto l = w.list(3000, false, false);
      play(l, 0, false, false), play(l, 1, false, false);
      const uint64_t given_was = split::line().given.load();
      std::array<double, 2> t{};
      for (int k = 0; k < 4; ++k) for (const int way : {0, 1}) t[way] += play(l, way, false, false).ms / 4;
      const uint64_t went = (split::line().given.load() - given_was) / 4;
      std::printf("  whole draws: 3,000 as dear as the game's, %u %% mesh calls, %u %% of them with their number known (%s): %.1f ms on one thread, %.1f on two, %.1f less; %llu went into the line\n", meshes, known, what, t[0], t[1], t[0] - t[1],
                  (unsigned long long)went);
      check(went > 2400, std::format("whole draws: of 3,000, {}, only {} went into the line", what, went));
    }
    {  // 2,200 draws and 2,900 dispatches in 48 turns, as many as a picture of exec403's cell has, each as dear as there; how they really lie among each other the line "LINE" of a run says
      split::g_dear[2] = 11000, w.mesh_share = 85, w.known = 41, w.runs_of = 45, w.run = 60;
      const auto l = w.list(2200, false, false);
      w.runs_of = w.run = 0;
      std::array<double, 2> t{};
      for (int k = 0; k < 5; ++k)
        for (const int way : {0, 1}) { const double ms = play(l, way, false, false).ms; if (k) t[size_t(way)] += ms / 4; }  // (not the first round)
      std::printf("  whole draws: %u draws and %u dispatches in turns, as dear as the game's: %.1f ms on one thread, %.1f with the draws on two\n", l->counts[12] + l->counts[13] + l->counts[129] + l->counts[61], l->counts[14], t[0], t[1]);
      check(t[1] < t[0], std::format("whole draws: in turns with dispatches {:.1f} and {:.1f} ms", t[0], t[1]));
      split::g_dear[2] = 0;
    }
    // (2026-12-29) The chase's first minute (a long session, one minute): 4,200 draws a picture, 43 us each, 7 of them ahead of execute_draw_fast, every 15th with a list of textures nobody has
    // seen; a third of the draws plain ones, most of them out of a buffer; 60 runs of draws with dispatches between them. With GDK_SPLIT_MORE and without it.
    split::g_dear[0] = 7000, split::g_dear[1] = 14000, split::g_dear[2] = 11000, split::g_dear[3] = 130000, w.mesh_share = 65, w.known = 70, w.runs_of = 70, w.run = 16, w.plain_calls = 60;
    {
      const auto l = w.list(4200, false, false);
      w.runs_of = w.run = 0, w.plain_calls = 0;
      std::array<double, 3> t{};
      std::array<uint64_t, 3> empties{};
      for (int k = 0; k < 5; ++k)
        for (const int way : {0, 1, 2}) {
          split::g_more = way != 1;
          const auto& n = split::g_told.n;
          const uint64_t had = std::accumulate(n.begin(), n.end(), uint64_t(0));
          const auto tally = split::line().tally;
          const uint64_t waited = split::line().waited, gave = split::g_told.ticks_give, c0 = __rdtsc();
          const double ms = play(l, way ? 1 : 0, false, false).ms;
          if (k == 4 && way) {
            const double per_ms = double(__rdtsc() - c0) / ms;  // (about: the picture is waited for as well)
            static_cast<void>(per_ms);
            LARGE_INTEGER f, q0, q1; QueryPerformanceFrequency(&f), QueryPerformanceCounter(&q0); const uint64_t t0 = __rdtsc(); Sleep(20); QueryPerformanceCounter(&q1);
            const double each = double(__rdtsc() - t0) / (double(q1.QuadPart - q0.QuadPart) * 1000 / double(f.QuadPart));
            const auto& now = split::line().tally;
            std::printf("    way %d: second thread %.1f ms for %llu, giver %.1f ms for %llu, giver waited %.1f, putting in %.1f, whole %.1f\n", way, double(now.ticks_second - tally.ticks_second) / each, (unsigned long long)(now.second - tally.second),
                        double(now.ticks_giver - tally.ticks_giver) / each, (unsigned long long)(now.giver - tally.giver), double(split::line().waited - waited) / each, double(split::g_told.ticks_give - std::min(gave, split::g_told.ticks_give)) / each, ms);
            for (size_t y = 0; y < split::kWhys; ++y) if (split::g_told.n[y]) std::printf("      why %zu: %llu times so far, %.1f ms\n", y, (unsigned long long)split::g_told.n[y], double(split::g_told.ticks[y]) / each);
            for (size_t y = 0; y < 256; ++y) if (split::g_told.slots[y] > 20) std::printf("      slot %zu: %u\n", y, split::g_told.slots[y]);
          }
          const uint64_t has = std::accumulate(n.begin(), n.end(), uint64_t(0));
          if (k) t[size_t(way)] += ms / 4, empties[size_t(way)] += (has >= had ? has - had : has) / 4;  // (not the first round; the log's line begins anew every ten seconds)
        }
      split::g_more = -1;
      std::printf("  whole draws: as the chase's first minute, %u draws and calls and %u dispatches: %.1f ms on one thread; %.1f on two with GDK_SPLIT_MORE=0 (the line emptied %llu times), %.1f with it (%llu times)\n",
                  l->counts[12] + l->counts[13] + l->counts[129] + l->counts[61], l->counts[14], t[0], t[1], (unsigned long long)empties[1], t[2], (unsigned long long)empties[2]);
      check(t[2] < t[0] && empties[2] < empties[1], std::format("whole draws: as in the chase: {:.1f} ms on one thread, {:.1f} and {:.1f} on two, emptied {} and {} times", t[0], t[1], t[2], empties[1], empties[2]));
    }
    split::g_dear[2] = split::g_dear[3] = 0;
    {  // (2026-12-30) GDK_SPLIT=3 as the replaying thread has it: pictures of one list each, first with draws so dear that this thread is the wall, then with few, then the dear ones again. Whether it asks by
       // itself, plays both ways, finds the second thread better, stays with it, lets go of it in the small ones and takes it again without asking. The hardware threads are said to be half idle, for others may be at
       // work on this machine; three times at the most for the same reason: what the two ways take is measured here, not made up.
      split::g_dear[0] = 15000, split::g_dear[1] = 45000, w.mesh_share = 65, w.known = 70;
      const auto busy = w.list(1600, false, false), light = w.list(60, false, false);
      for (const int way : {0, 1}) play(busy, way, false, false), play(light, way, false, false);
      const Came one = play(busy, 0, false, true);
      split_choice::Choice& c = split::choice();
      const auto picture = [&](const std::shared_ptr<const ListRecord>& r) {  // whether it had the second thread
        play(r, split::kByChoice, false, false);
        const bool second = split::went();
        split::g_chosen.idle_at = 1ull << 62, split::g_chosen.idle = 0.5;
        split::g_forced = split::kByChoice, split::picture_over(), split::g_forced = 0;
        return second;
      };
      split::went();
      uint32_t tries = 0, with = 0, without = 0, before_it = 0, kept = 0, small_with = 0, again = 0, asked_again = 0, unlike_it = 0;
      const split_choice::Choice::Answer* a = nullptr;
      do {
        c = {}, split::g_chosen = {}, a = nullptr, with = without = before_it = 0, ++tries;
        for (int k = 0; k < 100 && !a; ++k) {
          const bool asks = c.asking(), second = picture(busy);
          ++(!asks ? before_it : second ? with : without);
          for (const auto& x : c.answers) if (x.known) a = &x;
        }
      } while (tries < 3 && !(a && a->on));
      const bool on = a && a->on;
      bool late = false;  // (8 s behind an answer it may be asked anew: a machine as slow as that is told nothing by the last part)
      const auto answered = std::chrono::steady_clock::now();
      if (on) {
        for (int k = 0; k < 8; ++k) kept += picture(busy);
        split::g_forced = split::kByChoice;
        unlike_it = !(play(busy, split::kByChoice, false, true).pictures == one.pictures), split::went();
        for (int k = 0; k < 24; ++k) { const bool second = picture(light); small_with += k >= 12 && second; }
        for (int k = 0; k < 20; ++k) { const bool second = picture(busy); again += k >= 12 && second, asked_again += c.asking(); }
        late = std::chrono::steady_clock::now() - answered > std::chrono::milliseconds(7500);
      }
      std::printf("  whole draws: GDK_SPLIT=3 by itself: asked after %u pictures, %u with the second thread and %u without, found %+.1f %% less time (try %u); then %u of 8 with it, %u of 12 small ones, %u of 8 of the first kind again, %u pictures differ\n", before_it, with, without,
                  a ? 100 * a->gain : 0.0, tries, kept, small_with, again, unlike_it);
      check(on && before_it < 20 && with >= 14 && without >= 7, std::format("whole draws: GDK_SPLIT=3 by itself: {} pictures until it asked, {} with and {} without in turns, answer {}", before_it, with, without, !a ? "none" : a->on ? "the second thread" : "one thread"));
      check(!on || (kept == 8 && !small_with && ((again == 8 && !asked_again) || late) && !unlike_it), std::format("whole draws: GDK_SPLIT=3 behind its answer: {} of 8 pictures with the second thread, {} small ones, {} of 8 again, {} of 20 in turns once more, {} pictures differ", kept, small_with, again, asked_again, unlike_it));
      c = {}, split::g_chosen = {};
    }
    split::g_dear[0] = split::g_dear[1] = 0, w.mesh_share = ~0u;
  }
#include "hle/d3d12x/play_feed_draws_test.inl"
  over();
  t_replay_thread = false;
}
void split_bench(const std::function<void(bool, const std::string&)>& check) {
  if (const char* only = std::getenv("GDK_TEST_ONLY"); only && std::string_view(only) == "split") return split_bench_alone(check);
  // this program once more, by itself
  std::wstring self(32768, 0);
  self.resize(GetModuleFileNameW(nullptr, self.data(), DWORD(self.size())));
  std::wstring line = L"\"" + self + L"\" selftest-park";
  SetEnvironmentVariableW(L"GDK_TEST_ONLY", L"split");
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  std::fflush(stdout);
  const bool begun = CreateProcessW(self.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
  SetEnvironmentVariableW(L"GDK_TEST_ONLY", nullptr);
  DWORD code = ~0u;
  if (begun) {
    if (WaitForSingleObject(pi.hProcess, 300000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 99);
    WaitForSingleObject(pi.hProcess, 5000), GetExitCodeProcess(pi.hProcess, &code), CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
  }
  check(begun && !code, std::format("whole draws on two threads, a program of its own: exit {}", int(code)));
}
// Ahead of everything else in that program: what is read once.
bool split_bench_begin() {
  const std::pair<const char*, const char*> values[] = {{"GDK_REPLAY_FAST", "1"}, {"GDK_COMPUTE_EXEC", "1"}, {"GDK_COMPUTE_IMAGES", "1"}, {"GDK_GPUVA_LAZY", "1"}, {"GDK_GPUVA_MIRROR", "1"}, {"GDK_REPLAY_TITLE_TEXTURES", "1"},
                                                        {"GDK_REPLAY_STRIPS", "1"}, {"GDK_REPLAY_MIXED_INTERP", "1"}, {"GDK_MESH_COUNTS_GPU", "1"}, {"GDK_DRAW_COUNTS_GPU", "1"}, {"GDK_RECORD_THREAD", "1"},
                                                        {"GDK_INFLIGHT_BATCHES", "8"}, {"GDK_FEED_GPU", "0"}, {"GDK_MESH_GUESS", "0"}, {"GDK_FRAME_COSTS", "1"}, {"GDK_START_EARLY_MS", ""}, {"GDK_PLAY_MODE", ""}, {"GDK_COUNT_SEEN", ""}, {"GDK_DRAWS_AHEAD", ""},
                                                        {"GDK_DRAWS_AHEAD_CHECK", ""}, {"GDK_LEAN_DRAWS", ""}, {"GDK_LEAN_MESHES", ""}, {"GDK_MESH_PLACED", ""}, {"GDK_MESH_SPACE_MB", "16"}, {"GDK_HELD_SHADOWS", ""}, {"GDK_SPLIT_LOOK", ""}, {"GDK_SPLIT", "0"}};
  for (const auto& [n, v] : values) if (!std::getenv(n) || !std::string_view(n).starts_with("GDK_RECORD")) _putenv_s(n, v);
  return TapeCalls::put_in() != 0;
}
