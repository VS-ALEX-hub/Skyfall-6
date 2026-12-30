// lean_form.inl (2026-12-23): GDK_TEST_LEAN_FORM=1: every synthetic compute test in the fast form (gfx10_lean.inl) against the interpreter.
// The fast form has no register dump, so each program gets a tail that stores its registers through a descriptor of its own: first which lane
// this is (v255), at the end v0..v19, EXEC / VCC / SCC as this lane sees them and s0..s31. Included by main.cpp.
struct LeanFormTally {
  int same = 0, wrong = 0, masks = 0, plain = 0, plain_wrong = 0, met = 0;
  std::map<std::string, std::pair<int, std::string>> left;  // reason -> count, one test's name
} g_lean_form;
constexpr uint32_t kLeanRow = 64, kLeanScalars = 23;  // dwords per lane; where s0 stands

// `scalars`: store s0..s31 too.
bool with_registers_stored(const Program& p, std::vector<uint32_t> code, const Layout& l, bool scalars, std::vector<uint32_t>& out, bool part = false) {  // part: some lanes are not there
  Asm head, tail;
  const uint32_t x = l.thread_shape[0], y = l.thread_shape[1];
  if (part) head.sop1("s_or_saveexec_b64", 100, I(-1));  // the lanes' numbers also for those that are not there
  if (x && (y > 1 || l.thread_shape[2] > 1)) {  // lane = v0 + X * (v1 + Y * v2)
    head.vop3("v_mad_u32_u24", 255, V(2), I(int(y)), V(1));
    head.vop3("v_mad_u32_u24", 255, V(255), I(int(x)), V(0));
  } else head.vop1("v_mov_b32", 255, V(0));
  if (l.tgid[0]) {
    head.vop1("v_mov_b32", 254, l.user_sgprs);
    head.vop3("v_mad_u32_u24", 255, V(254), kLit, V(255), l.threads);
  }
  if (part) head.sop1("s_mov_b64", 126, 100), head.sopc("s_cmp_lg_u32", I(0), I(0));  // SCC 0 as at the start
  tail.sop2("s_cselect_b32", 102, I(1), I(0));
  if (l.wave64) tail.sop1("s_mov_b64", 100, 126), tail.sop1("s_mov_b64", 126, I(-1));
  else tail.sop1("s_mov_b32", 100, 126), tail.sop1("s_mov_b32", 126, I(-1));
  tail.vop3("v_cndmask_b32", 252, I(0), I(1), 106);
  tail.vop3("v_cndmask_b32", 251, I(0), I(1), 100);
  tail.vop1("v_mov_b32", 250, 102);
  tail.vop2("v_lshlrev_b32", 254, I(8), V(255));
  tail.sop1("s_mov_b32", 96, I(0));
  tail.sop1("s_mov_b32", 97, I(1));  // address 1 << 32: the dump
  tail.sop1("s_mov_b32", 98, kLit, 1u << 24);
  tail.sop1("s_mov_b32", 99, kLit, 0x30000FACu);  // raw
  for (uint32_t k = 0; k < kDumpVgprs; ++k) tail.mubuf("buffer_store_dword", k, 254, 96, I(0), 4 * k, true, false);
  tail.mubuf("buffer_store_dword", 252, 254, 96, I(0), 4 * kDumpVgprs, true, false);
  tail.mubuf("buffer_store_dword", 251, 254, 96, I(0), 4 * kDumpVgprs + 4, true, false);
  tail.mubuf("buffer_store_dword", 250, 254, 96, I(0), 4 * kDumpVgprs + 8, true, false);
  for (uint32_t k = 0; k < kDumpSgprs && scalars; ++k) tail.vop1("v_mov_b32", 253, k), tail.mubuf("buffer_store_dword", 253, 254, 96, I(0), 4 * (kLeanScalars + k), true, false);
  tail.sopp("s_endpgm");
  // [head] [program] [tail], or with constants behind the program: [branch to the head] [tail] [head] [program] [constants]
  out.clear();
  size_t at, to;
  if (p.tail.empty()) {
    out = head.w, at = out.size(), to = at + code.size();
  } else {
    Asm jump;
    jump.sopp("s_branch", uint16_t(tail.w.size()));
    out = jump.w, to = out.size(), out.insert(out.end(), tail.w.begin(), tail.w.end());
    out.insert(out.end(), head.w.begin(), head.w.end()), at = out.size();
  }
  for (const auto& in : p.instructions) {
    if (!in.name) return false;
    if (std::string_view(in.name) != "s_endpgm") continue;
    const int64_t d = int64_t(to) - int64_t(at + in.offset / 4 + 1);
    if (d < -32768 || d > 32767) return false;
    Asm b;
    b.sopp("s_branch", uint16_t(int16_t(d)));
    code[in.offset / 4] = b.w[0];
  }
  out.insert(out.end(), code.begin(), code.end());
  if (p.tail.empty()) out.insert(out.end(), tail.w.begin(), tail.w.end());
  return true;
}
// `plain` (2026-12-26): the program as it is, only what it leaves in memory counts. With its registers stored every value is read by something, and a value the fast form had
// left out was never missed: the title's test of bodies took its vertices from a wrong address for two days, and all tests passed.
void run_lean_form(const Test& t, const Program& p0, const std::vector<uint32_t>& code, const Launch& launch, const RunResult& ref, bool plain = false) {
  namespace vc = gdk::hle::vkhost::compute;
  using K = LeanBinding;
  const auto leave = [&](std::string why) {
    if (plain) why = "without its registers: " + why;
    auto& e = g_lean_form.left[why.substr(0, 110)];
    if (!e.first++) e.second = t.name;
  };
  Layout as_asked = t.layout;
  as_asked.brief_votes = std::getenv("GDK_TEST_LEAN_BRIEF") != nullptr;  // (2026-12-26) the shorter exchange between the host subgroups of a wave, for every test
  as_asked.renewed = std::getenv("GDK_TEST_LEAN_OLD_TEXT") == nullptr;   // (2026-12-26) the newest rules; set: the text programs have that are not renewed
  as_asked.own_walks = std::getenv("GDK_TEST_LEAN_WALKS") != nullptr;    // (2026-12-26) the finer account of what a branch leaves behind that comes with free walks, for every test
  const Layout& l = as_asked;
  if (!t.images.empty()) return leave("test: images");
  if ((l.active_threads && (!l.wave64 || t.groups > 1)) || (t.groups > 1 && !l.tgid[0])) return leave("test: launch");
  const uint32_t count = l.active_threads ? l.active_threads : t.thread_count;
  LeanProgram lean;
  Program p;
  bool stored = true;  // the scalars too
  std::shared_ptr<const DescriptorPlan> plan;
  DescriptorValues val;
  std::vector<std::pair<uint64_t, uint64_t>> ranges;
  bool windows = false;  // (2026-12-24) memory found at run time: the test's memory is window 0
  const uint64_t mem_bytes = launch.memory.size() * 4;
  for (const bool scalars : {true, false}) {
    std::vector<uint32_t> words = code;
    if (!plain && !with_registers_stored(p0, code, l, scalars, words, count != 0)) return leave("test: no room for the branches");
    p = build_program(words);
    if (!p.ok()) return leave("test: does not decode with its tail");
    plan = descriptor_plan(p, l.user_sgprs, l.wave64);
    evaluate_descriptors(*plan, std::span<const uint32_t>(launch.user).first(std::min<size_t>(l.user_sgprs, launch.user.size())), [&](uint64_t a, uint32_t* w, uint32_t n) {
      for (uint32_t k = 0; k < n; ++k) w[k] = a / 4 + k < launch.memory.size() ? launch.memory[size_t(a / 4) + k] : 0u;
      return true;
    }, val, 0);
    LeanFacts facts;
    facts.counted = count != 0;
    facts.images.resize(plan->images.size()), facts.samplers.resize(plan->samplers.size());
    ranges.assign(plan->buffers.size(), {});
    for (size_t k = 0; k < plan->buffers.size(); ++k) {
      const auto& b = plan->buffers[k];
      const auto& w = val.buffers[k];
      auto& n = facts.buffers.emplace_back();
      auto& [base, bytes] = ranges[k];
      if (b.found) { windows = true; continue; }
      if (b.pointer) base = (uint64_t(w[0]) | uint64_t(w[1] & 0xFFFF) << 32) & ~3ull, bytes = b.scalar_open || b.vector ? 1u << 28 : b.reach;
      else {
        const uint32_t stride = (w[1] >> 16) & 0x3FFF;
        base = uint64_t(w[0]) | uint64_t(w[1] & 0xFFFF) << 32, bytes = stride && ((w[3] >> 28) & 3) != 3 ? uint64_t(w[2]) * stride : uint64_t(w[2]);
        if (b.indexed) n.stride = uint16_t(stride);
        if (b.selected) n.select = uint16_t(w[3] & 0xFFF);
        if (b.formatted) n.format = uint8_t((w[3] >> 12) & 0x7F);
      }
      n.rest = base & 15 ? 2 : (base & 63) || b.anywhere ? 1 : 0;
    }
    lean_keep_descriptors = std::getenv("GDK_TEST_OLD_KEEP") == nullptr;  // (set: the fault of before 2026-12-26 is back, to see that the tests notice it)
    lean_narrow_stores = std::getenv("GDK_TEST_NO_NARROW") ? 0u : gdk::hle::vkhost::info().narrow_stores;  // (set: one and two bytes as atomics on their word)
    lean_raw_memory = std::getenv("GDK_TEST_LEAN_RAW") != nullptr;  // run-time memory by its address on the GPU, not through the windows
    lean_byte_dots = gdk::hle::vkhost::info().byte_dots && std::getenv("GDK_TEST_NO_DOTS") == nullptr;
    lean_half_floats = gdk::hle::vkhost::info().half_floats && std::getenv("GDK_TEST_NO_HALVES") == nullptr;
    lean_waves_in_step = std::getenv("GDK_TEST_LEAN_STEP") != nullptr || std::string_view(t.name).starts_with("waves part: ");  // groups of several waves with their waves in step, not a wave per thread
    lean_waves_apart = std::getenv("GDK_TEST_LEAN_APART") != nullptr;  // ... and each wave a group of its own where that can be
    lean = emit_lean(p, l, *plan, facts);
    if (stored = scalars && !plain; lean.error.empty()) break;
    if (!scalars) return leave(lean.error);
  }
  expect(lean.unkept.empty(), std::string("fast form") + (plain ? ", without its registers" : "") + ": every value it reads is kept" + (lean.unkept.empty() ? std::string() : " - NOT: " + lean.unkept));
  // (2026-12-26, exec358) Several waves in a group and a branch they can take differently, an exchange behind it: all of them walk both sides (LeanEmitter::part, `ww`). Without that one waits at the exchange for the
  // others for ever, and Windows resets the chip: such a text is not run.
  if (std::string_view(t.name).starts_with("waves part: ") && lean.hlsl.find("bool win = true;") != std::string::npos && lean.hlsl.find(", ww") == std::string::npos) {
    ++g_lean_form.wrong;
    return expect(false, "fast form: the waves of a group can part at a branch with an exchange behind it: not run");
  }
  std::vector<uint32_t> words;
  if (windows)  // the test's memory begins at address 0
    for (const std::string_view from : {std::string_view("(h != 0u || a >= 0x10000u)"), std::string_view("(hi != 0u || lo >= 0x10000u)")})
      for (size_t at; (at = lean.hlsl.find(from)) != std::string::npos;) lean.hlsl.replace(at, from.size(), "true");
  try {
    const std::array<const wchar_t*, 5> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = ShaderCompiler::spirv_background().compile(lean.hlsl, L"main", L"cs_6_6", args);
    words.resize(spv.size() / 4), std::memcpy(words.data(), spv.data(), words.size() * 4);
  } catch (const std::exception& e) {
    ++g_lean_form.wrong;
    return expect(false, std::string("fast form: dxc: ") + std::string(e.what()).substr(0, 300));
  }
  std::vector<vc::Binding> layout;
  std::string err;
  const uint32_t lanes = l.threads * t.groups;
  auto mem = vc::make_buffer(mem_bytes, lean_raw_memory), dump = vc::make_buffer(uint64_t(lanes) * kLeanRow * 4, lean_raw_memory), zero = vc::make_buffer(65536), sink = vc::make_buffer(65536), own = vc::make_buffer(65536);
  std::memcpy(mem.map, launch.memory.data(), size_t(mem_bytes)), std::memset(dump.map, 0, size_t(dump.size)), std::memset(zero.map, 0, 65536);
  std::memset(own.map, 0, 65536);
  if (!plan->tail.empty()) std::memcpy(static_cast<uint8_t*>(own.map) + (plan->tail_at - kCodeBase), plan->tail.data(), plan->tail.size() * 4);
  std::vector<vc::Buffer> made;
  made.reserve(lean.bindings.size());
  vc::Buffer table, want;
  std::vector<vc::ArrayElement> elements;
  if (windows) {
    table = vc::make_buffer(uint64_t(kLeanMemoryAll) * 16), want = vc::make_buffer(65536);
    auto* const w = static_cast<uint32_t*>(table.map);
    std::memset(w, 0, size_t(table.size)), std::memset(want.map, 0, 65536);
    w[0] = 1, w[8 / 4] = 2;  // 512 MiB numbers 0 (address 0) and 8 (4 GiB: the dump)
    for (size_t k = 128 * 4; k < size_t(kLeanMemoryPutTable) * 4; ++k) w[k] = ~0u;
    for (size_t k = 0; k < 2; ++k) {  // where the test's memory and the dump lie on the GPU
      const uint64_t at = (k ? dump : mem).address;
      w[size_t(kLeanMemorySegments) * 4 + 2 * k] = uint32_t(at), w[size_t(kLeanMemorySegments) * 4 + 2 * k + 1] = uint32_t(at >> 32);
    }
  }
  for (const K& b : lean.bindings) {
    if (b.kind == K::open_memory) {
      layout.push_back({b.binding, vc::BindingType::storage_buffer, kLeanWindows});
      for (uint32_t k = 0; k < kLeanWindows; ++k) {
        vc::ArrayElement e{b.binding, k};
        e.buffer = k == 0 ? &mem : k == 1 ? &dump : &zero;
        elements.push_back(e);
      }
      continue;
    }
    if (b.kind == K::open_memory_table || b.kind == K::open_memory_want) {
      const bool t0 = b.kind == K::open_memory_table;
      layout.push_back({b.binding, t0 ? vc::BindingType::uniform_buffer : vc::BindingType::storage_buffer});
      vc::Buffer& e = made.emplace_back();
      e.owned = false, e.buffer = (t0 ? table : want).buffer, e.size = (t0 ? table : want).size;
      continue;
    }
    if (b.kind != K::uniform_buffer && b.kind != K::storage_buffer) return leave("test: a binding that is no buffer");
    const bool uniform = b.kind == K::uniform_buffer;
    layout.push_back({b.binding, uniform ? vc::BindingType::uniform_buffer : vc::BindingType::storage_buffer});
    const auto [base, bytes] = ranges[b.index];
    const uint64_t low = base & 0xFFFFFFFFull, at = low & ~63ull;
    uint64_t n = ((low & 63) + bytes + 3) & ~3ull;
    if (uniform) n = std::min<uint64_t>(n, kLeanUniformBytes);
    const vc::Buffer* from = base >> 32 == 0 ? &mem : base >> 32 == 1 ? &dump : base >> 32 == kLeanCodeSegment ? &own : nullptr;
    const uint64_t off = from == &own ? at - kCodeBase : at;
    vc::Buffer& e = made.emplace_back();
    e.owned = false;
    if (from && bytes && off < from->size) e.buffer = from->buffer, e.offset = from->offset + off, e.size = std::min<uint64_t>(n, from->size - off);
    else e.buffer = (plan->buffers[b.index].stored ? sink : zero).buffer, e.size = 65536;
  }
  std::vector<uint32_t> push(size_t(lean.push_bytes + 3) / 4, 0);
  for (size_t k = 0; k < size_t(lean.push_user) * 4 && k < launch.user.size(); ++k) push[k] = launch.user[k];
  for (size_t k = 0; k < lean.extras.size(); ++k) push[size_t(lean.push_user) * 4 + k] = lean.extras[k].kind == LeanExtra::buffer_rest ? uint32_t(ranges[lean.extras[k].index].first & 63)
                                                                                            : lean.extras[k].kind == LeanExtra::thread_count ? (lean.extras[k].part ? 1u : count) : 0u;
  static const uint32_t width = [] { const char* v = std::getenv("GDK_TEST_LEAN_WIDTH"); return v ? uint32_t(std::atoi(v)) : 0u; }();  // (2026-12-26) 8, 16 or 32 lanes a host subgroup: at 8 a wave is four or eight of them
  if (lean.notes.find(" meetings") != std::string::npos) ++g_lean_form.met;
  auto pipe = vc::create(words, "main", layout, lean.push_bytes, vc::kPlainSets | width, &err);
  std::vector<const vc::Buffer*> bufs;
  for (const auto& b : made) bufs.push_back(&b);
  if (!pipe || vc::dispatch(*pipe, bufs, {reinterpret_cast<const uint8_t*>(push.data()), lean.push_bytes}, t.groups * lean.split, 1, 1, &err, elements) < 0) {
    ++g_lean_form.wrong;
    return expect(false, "fast form: " + err.substr(0, 300));
  }
  const uint32_t* got = static_cast<const uint32_t*>(dump.map);
  std::string diff, masks;
  for (uint32_t lane = 0; lane < l.lanes() && diff.empty() && !plain; ++lane) {
    const uint32_t *g = got + size_t(lane) * kLeanRow, *r = ref.dump.data() + size_t(lane) * kDumpPerLane;
    const auto mask = [&](uint32_t w) { return (w >> (lane & 31)) & 1; };
    for (uint32_t k = 0; k < kDumpVgprs && diff.empty(); ++k)
      if (g[k] != r[kDumpSgprs + 3 + k]) diff = std::format("lane {} v{}: interpreter 0x{:x}, fast form 0x{:x}", lane, k, r[kDumpSgprs + 3 + k], g[k]);
    const std::pair<const char*, std::pair<uint32_t, uint32_t>> flags[] = {{"vcc", {g[kDumpVgprs], mask(r[kDumpSgprs])}}, {"exec", {g[kDumpVgprs + 1], mask(r[kDumpSgprs + 1])}}, {"scc", {g[kDumpVgprs + 2], r[kDumpSgprs + 2]}}};
    for (const auto& [name, x] : flags) if (x.first != x.second && diff.empty()) diff = std::format("lane {} {}: interpreter {}, fast form {}", lane, name, x.second, x.first);
    for (uint32_t k = 0; k < kDumpSgprs && stored && masks.empty(); ++k)  // a lane mask holds this lane's bit only
      if (const uint32_t v = g[kLeanScalars + k]; v != r[k] && v != mask(r[k])) masks = std::format("lane {} s{}: interpreter 0x{:x}, fast form 0x{:x}", lane, k, r[k], v);
  }
  const uint32_t* now = static_cast<const uint32_t*>(mem.map);
  for (size_t k = 0; k < launch.memory.size() && diff.empty(); ++k) {
    const uint32_t want = t.thread_count && k >= kCountedAt + t.thread_count ? launch.memory[k] : ref.memory[k];  // (the interpreter ran whole groups)
    if (now[k] != want) diff = std::format("memory dword {}: interpreter 0x{:08x}, fast form 0x{:08x}", k, want, now[k]);
  }
  if (plain) {
    ++(diff.empty() ? g_lean_form.plain : g_lean_form.plain_wrong);
    expect(diff.empty(), "fast form, without its registers: memory matches" + (diff.empty() ? std::string() : " - FIRST DIFFERENCE " + diff));
    return;
  }
  ++(diff.empty() ? g_lean_form.same : g_lean_form.wrong);
  if (!masks.empty()) ++g_lean_form.masks, std::printf("  (scalars: %s)\n", masks.c_str());
  expect(diff.empty(), "fast form: registers and memory match" + (diff.empty() ? std::string() : " - FIRST DIFFERENCE " + diff));
  if (const char* d = std::getenv("GDK_DUMP_TEST"); d && std::string_view(t.name).starts_with(d))
    if (FILE* f = std::fopen("test_lean.hlsl", "w")) std::fputs(lean.hlsl.c_str(), f), std::fclose(f);
  if (diff.empty()) run_lean_form(t, p0, code, launch, ref, true);
}

// (2026-12-24) The two planes of a present: compute::lay_over (sent off, not waited for) gives the same picture, bit for bit, as the two draws that are waited for,
// also when one follows another at once and when the target is used again while the one before may still be on its way.
int run_layers() {
  namespace vc = gdk::hle::vkhost::compute;
  constexpr uint32_t kW = 320, kH = 180;
  const auto bad = [](const std::string& why) { std::printf("  FAIL layers: %s\n", why.c_str()); return 1; };
  const char* vs = "struct O { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
                   "O main(uint id : SV_VertexID) { O o; float2 uv = float2((id << 1) & 2, id & 2); o.uv = uv;\n"
                   "  o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0); return o; }\n";
  const char* ps = "[[vk::binding(0, 0)]] Texture2D<float4> t;\n[[vk::binding(1, 0)]] SamplerState s;\n"
                   "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0 { return t.SampleLevel(s, uv, 0.0); }\n";
  std::string err;
  std::unique_ptr<vc::Pipeline> copy, blend;
  try {
    const std::vector<const wchar_t*> args = {L"-spirv", L"-fspv-target-env=vulkan1.3"};
    const auto a = ShaderCompiler::spirv().compile(vs, L"main", L"vs_6_6", args), b = ShaderCompiler::spirv().compile(ps, L"main", L"ps_6_6", args);
    std::vector<uint32_t> v(a.size() / 4), p(b.size() / 4);
    std::memcpy(v.data(), a.data(), v.size() * 4), std::memcpy(p.data(), b.data(), p.size() * 4);
    const std::vector<vc::Binding> bindings = {{0, vc::BindingType::sampled_image, 1}, {1, vc::BindingType::sampler, 1}};
    VkPipelineColorBlendAttachmentState at{};
    at.colorWriteMask = 15;
    copy = vc::create_graphics(v, p, bindings, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &at);
    at.blendEnable = VK_TRUE, at.colorBlendOp = at.alphaBlendOp = VK_BLEND_OP_ADD;
    at.srcColorBlendFactor = at.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, at.dstColorBlendFactor = at.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend = vc::create_graphics(v, p, bindings, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, &at);
  } catch (const std::exception& e) { return bad(std::string(e.what()).substr(0, 400)); }
  if (!copy || !blend) return bad(err);
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, si.maxLod = VK_LOD_CLAMP_NONE;
  const vc::Sampler smp = vc::make_sampler(si);
  auto one = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, kW, kH, 4, &err), two = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, kW, kH, 4, &err);
  std::vector<uint8_t> zero(size_t(kW) * kH * 4), want = zero, got = zero, px = zero;
  if (!one.image || !two.image || !vc::upload(one, zero, &err) || !vc::upload(two, zero, &err)) return bad(err);
  std::array<vc::Image, 6> pics;
  for (size_t k = 0; k < pics.size(); ++k) {  // the lower layer at this size, the upper one at another (the title's are 1080p and less), its alpha from none to full
    const uint32_t w = k & 1 ? 200u : kW, h = k & 1 ? 100u : kH;
    pics[k] = vc::make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, 0, 4, &err);
    px.resize(size_t(w) * h * 4);
    for (size_t i = 0; i < px.size(); ++i) px[i] = uint8_t((i * 2654435761u + k * 40503u) >> 13);
    if (!pics[k].image || !vc::upload(pics[k], px, &err)) return bad(err);
  }
  const float black[4] = {0, 0, 0, 1};
  for (size_t turn = 0; turn < 30; ++turn) {
    const vc::Image &under = pics[turn * 2 % 6], &over = pics[turn * 2 % 6 + 1], &other = pics[(turn * 2 + 2) % 6];
    const vc::ArrayElement e0[2] = {{0, 0, under.view}, {1, 0, VK_NULL_HANDLE, smp.sampler}}, e1[2] = {{0, 0, over.view}, {1, 0, VK_NULL_HANDLE, smp.sampler}};
    if (vc::draw(*copy, {}, one, 3, black, &err, e0) < 0 || vc::draw(*blend, {}, one, 3, nullptr, &err, e1) < 0) return bad(err);
    for (size_t k = 0; k < turn % 5; ++k) if (!vc::lay_over(*copy, *blend, two, other.view, over.view, smp.sampler, &err)) return bad(err);
    if (!vc::lay_over(*copy, *blend, two, under.view, over.view, smp.sampler, &err)) return bad(err);
    if (!vc::download(one, want, &err) || !vc::download(two, got, &err)) return bad(err);  // (the download is queued behind it)
    if (want != got) return bad(std::format("turn {}: the pictures differ from byte {} on", turn, std::mismatch(want.begin(), want.end(), got.begin()).first - want.begin()));
    if (std::all_of(want.begin(), want.end(), [&](uint8_t b) { return b == want[0]; })) return bad("the picture is empty");
  }
  vc::finish_layers();
  std::printf("  ok   layers: 30 pictures the same with and without waiting\n");
  return 0;
}
// (2026-12-24) The 64-bit maximum of a compute program (the strands of hair, pso 53326): many threads at few texels, compared with the maximum worked out here. Every
// value counts: one that is lost to a race, or a texel half of one value and half of another, shows.
int run_image_maxima() {
  namespace vc = gdk::hle::vkhost::compute;
  constexpr uint32_t kLanes = 32, kGroups = 512, kW = 4, kH = 2;
  Asm a;
  a.tsharp(40, 0x1000, 62, kW, kH);
  a.vop1("v_mov_b32", 1, 0);                              // s0: the group
  a.vop3("v_mad_u32_u24", 1, V(1), I(32), V(0));          // the thread's number
  a.vop3("v_mul_lo_u32", 2, V(1), kLit, 0, 0x9E3779B1u);
  a.vop2("v_lshrrev_b32", 4, I(30), 2);                   // x 0..3
  a.vop3("v_bfe_u32", 5, V(2), I(20), I(1));              // y 0..1
  a.vop3("v_mul_lo_u32", 6, V(1), kLit, 0, 0x85EBCA6Bu);  // the low half
  a.vop3("v_bfe_u32", 7, V(2), I(8), I(4));               // the high half: 16 values, so that the low one decides
  a.mimg("image_load", 10, 4, 40, 0x3);
  a.vop3("v_cmp_lt_u64", 106, V(10), V(6));
  a.sop2("s_and_b32", kExec, kExec, 106);
  a.mimg("image_atomic_umax", 6, 4, 40, 0x3);
  a.sopp("s_endpgm");
  const Program p = build_program(a.w);
  Layout l;
  l.threads = kLanes, l.user_sgprs = 0, l.tgid[0] = true;
  const auto bad = [](const std::string& why) { std::printf("  FAIL 64-bit image maxima: %s\n", why.c_str()); return 1; };
  if (!p.ok()) return bad("does not decode");
  const auto plan = descriptor_plan(p, l.user_sgprs, l.wave64);
  if (!plan || plan->images.size() != 1 || !plan->images[0].atomic64) return bad("the plan has no such image");
  LeanFacts facts;
  facts.images.resize(1), facts.images[0].type = 1;
  LeanProgram lean = emit_lean(p, l, *plan, facts);
  if (!lean.error.empty()) return bad(lean.error);
  if (const char* f = std::getenv("GDK_TEST_MAXIMA_HLSL")) {  // <file>: used instead when it is there, written when it is not
    if (FILE* h = std::fopen(f, "rb")) {
      std::string s(1 << 20, '\0');
      s.resize(std::fread(s.data(), 1, s.size(), h)), std::fclose(h), lean.hlsl = s;
    } else if (FILE* o = std::fopen(f, "wb")) std::fwrite(lean.hlsl.data(), 1, lean.hlsl.size(), o), std::fclose(o);
  }
  std::vector<uint32_t> words;
  try {
    const std::array<const wchar_t*, 5> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = ShaderCompiler::spirv_background().compile(lean.hlsl, L"main", L"cs_6_6", args);
    words.resize(spv.size() / 4), std::memcpy(words.data(), spv.data(), words.size() * 4);
  } catch (const std::exception& e) { return bad(std::string(e.what()).substr(0, 400)); }
  std::string err;
  auto im = vc::make_image(VK_FORMAT_R32G32_UINT, kW, kH, 1, 0, 8, &err);
  std::vector<uint32_t> texels(kW * kH * 2, 0), want = texels;
  auto locks = vc::make_buffer(kLeanLocks * 4);
  std::memset(locks.map, 0, size_t(locks.size));
  std::vector<vc::Binding> layout;
  std::vector<const vc::Buffer*> bufs;
  std::vector<vc::ArrayElement> elements;
  for (const auto& b : lean.bindings) {
    if (b.kind == LeanBinding::storage_image) layout.push_back({b.binding, vc::BindingType::storage_image}), elements.push_back({b.binding, 0, im.view});
    else if (b.kind == LeanBinding::pixel_locks) layout.push_back({b.binding, vc::BindingType::storage_buffer}), bufs.push_back(&locks);
    else return bad(std::format("a binding of kind {}", uint32_t(b.kind)));
  }
  for (uint32_t i = 0; i < kGroups * kLanes; ++i) {
    const uint32_t h = i * 0x9E3779B1u, at = (h >> 30) + kW * ((h >> 20) & 1), lo = i * 0x85EBCA6Bu, hi = (h >> 8) & 15;
    if (hi > want[at * 2 + 1] || (hi == want[at * 2 + 1] && lo > want[at * 2])) want[at * 2] = lo, want[at * 2 + 1] = hi;
  }
  std::vector<uint32_t> push((lean.push_bytes + 3) / 4, 0);
  auto pipe = vc::create(words, "main", layout, lean.push_bytes, vc::kPlainSets, &err);
  if (!pipe) return bad(err);
  for (int turn = 0; turn < 20; ++turn) {
    std::fill(texels.begin(), texels.end(), 0u);
    if (!vc::upload(im, {reinterpret_cast<const uint8_t*>(texels.data()), texels.size() * 4}, &err)) return bad(err);
    const double ms = vc::dispatch(*pipe, bufs, {reinterpret_cast<const uint8_t*>(push.data()), lean.push_bytes}, kGroups * lean.split, 1, 1, &err, elements);
    if (ms < 0 || !vc::download(im, {reinterpret_cast<uint8_t*>(texels.data()), texels.size() * 4}, &err)) return bad(err);
    std::string off;
    for (size_t k = 0; k < texels.size(); k += 2)
      if (texels[k] != want[k] || texels[k + 1] != want[k + 1]) off += std::format("; texel {}: {:x} {:08x}, should be {:x} {:08x}", k / 2, texels[k + 1], texels[k], want[k + 1], want[k]);
    if (!off.empty()) return bad(std::format("turn {}{}", turn, off));
    if (!turn) std::printf("  %u threads at %u texels: %.2f ms\n", kGroups * kLanes, kW * kH, ms);
  }
  for (uint32_t k = 0; k < kLeanLocks; ++k) if (static_cast<const uint32_t*>(locks.map)[k]) return bad("a lock is still held");
  std::printf("  ok   64-bit image maxima: every texel holds the largest value, 20 times\n");
  return 0;
}
// (2026-12-24, late) A gather from an integer image, as story pso 53958 reads the stencil: through the second component (DST_SEL 0x220), and then its bits. The fast
// form took the texels as numbers: 5 came out as the bits of 5.0.
int run_integer_gather(bool linear, bool found = false) {  // found (2026-12-26): the T# is only known at run time, its image stands in the open image table. It gave 0.
  namespace vc = gdk::hle::vkhost::compute;
  constexpr uint32_t kW = 4, kH = 4;
  Asm a;
  a.tsharp(40, 0x1000, 5, kW, kH, 0x220);
  a.tsharp(48, 0x2000, 20, kW, kH);
  a.ssharp(72, 2, 0, 0);                                  // clamp, nearest
  if (found) for (uint32_t k = 40; k < 48; ++k) a.vop1("v_mov_b32", 20, k), a.vop1("v_readfirstlane_b32", k, V(20));
  a.vop3("v_bfe_u32", 7, V(0), I(0), I(2));               // the texel this thread stores
  a.vop3("v_bfe_u32", 8, V(0), I(2), I(2));
  for (uint32_t k = 0; k < 2; ++k) {                      // (texel + 0.75) / 4: the footprint begins at the texel
    a.vop1("v_cvt_f32_u32", 1 + k, V(7 + k));
    a.vop2("v_add_f32", 1 + k, kLit, 1 + k, F(0.75f));
    a.vop2("v_mul_f32", 1 + k, kLit, 1 + k, F(0.25f));
  }
  a.mimg("image_gather4_lz", 3, 1, 40, 0x2, 1, 72);
  for (uint32_t k = 1; k < 4; ++k) {
    a.vop2("v_lshlrev_b32", 3 + k, I(int(8 * k)), 3 + k);
    a.vop2("v_or_b32", 3, V(3), 3 + k);
  }
  a.mimg("image_store", 3, 7, 48, 0x1);
  a.sopp("s_endpgm");
  const Program p = build_program(a.w);
  Layout l;
  l.threads = 32, l.user_sgprs = 0;
  const auto bad = [](const std::string& why) { std::printf("  FAIL gather from an integer image: %s\n", why.c_str()); return 1; };
  if (!p.ok()) return bad("does not decode");
  const auto plan = descriptor_plan(p, l.user_sgprs, l.wave64);
  if (!plan || plan->images.size() != 2 || plan->samplers.size() != 1) return bad("the plan is another");
  const uint32_t in = plan->images[0].stored ? 1 : 0;
  if ((plan->images[in].open != 0) != found) return bad("the plan is another");
  LeanFacts facts;
  facts.images.resize(2), facts.samplers.resize(1);
  facts.images[0].type = facts.images[1].type = 1, facts.images[1 - in].select = LeanFacts::kLeanIdentity, facts.images[in].select = 0x220;
  const LeanProgram lean = emit_lean(p, l, *plan, facts);
  if (!lean.error.empty()) return bad(lean.error);
  std::vector<uint32_t> words;
  try {
    const std::array<const wchar_t*, 5> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = ShaderCompiler::spirv_background().compile(lean.hlsl, L"main", L"cs_6_6", args);
    words.resize(spv.size() / 4), std::memcpy(words.data(), spv.data(), words.size() * 4);
  } catch (const std::exception& e) { return bad(std::string(e.what()).substr(0, 400)); }
  std::string err;
  auto from = vc::make_image(VK_FORMAT_R8_UINT, kW, kH, 1, 0, 1, &err), to = vc::make_image(VK_FORMAT_R32_UINT, kW, kH, 1, 0, 4, &err);
  if (!from.image || !to.image) return bad(err);
  std::vector<uint8_t> texels(kW * kH);
  for (uint32_t k = 0; k < texels.size(); ++k) texels[k] = uint8_t(k * 37);  // 0, 37, 74 ...
  std::vector<uint32_t> got(kW * kH, 0);
  if (!vc::upload(from, texels, &err) || !vc::upload(to, {reinterpret_cast<const uint8_t*>(got.data()), got.size() * 4}, &err)) return bad(err);
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (linear) si.magFilter = si.minFilter = VK_FILTER_LINEAR;
  const auto sampler = vc::make_sampler(si);
  std::vector<vc::Binding> layout;
  std::vector<vc::ArrayElement> elements;
  // The open image table with one row, as lean_open_images() writes it: key; element 0, 2D, an integer image, its DST_SEL; scale 1; size.
  auto table = vc::make_buffer((1 + kLeanOpenRows) * 16), wanted = vc::make_buffer(65536);
  if (!table.map || !wanted.map) return bad("no memory");
  std::memset(table.map, 0, (1 + kLeanOpenRows) * 16), std::memset(wanted.map, 0, 65536);
  const uint32_t tsharp[8] = {0x1000, 5u << 20 | 3u << 30, 3u << 14, 0x220u | 9u << 28, 0, 0, 0, 0}, key = lean_open_key(tsharp);  // as a.tsharp() has it
  auto* const rows = static_cast<uint32_t*>(table.map);
  for (uint32_t k = 0; k < kLeanOpenRows; ++k) rows[4 * (1 + k) + 1] = ~0u;
  rows[0] = 1;
  const uint32_t row[4] = {key, 1u << 12 | 256u | 512u | 0x220u << 16, 256u | 256u << 16, (kW - 1) | (kH - 1) << 16};
  std::copy(row, row + 4, rows + 4 * (1 + (key >> 25)));
  std::vector<const vc::Buffer*> buffers;
  for (const auto& b : lean.bindings) {
    if (b.kind == LeanBinding::storage_image) layout.push_back({b.binding, vc::BindingType::storage_image}), elements.push_back({b.binding, 0, to.view});
    else if (b.kind == LeanBinding::sampled_image) layout.push_back({b.binding, vc::BindingType::sampled_image}), elements.push_back({b.binding, 0, from.view});
    else if (b.kind == LeanBinding::sampler) layout.push_back({b.binding, vc::BindingType::sampler}), elements.push_back({b.binding, 0, VK_NULL_HANDLE, sampler.sampler});
    else if (b.kind == LeanBinding::open_uints) layout.push_back({b.binding, vc::BindingType::sampled_image, lean_open_count(b.index, true)}), elements.push_back({b.binding, 0, from.view});
    else if (b.kind == LeanBinding::open_floats) layout.push_back({b.binding, vc::BindingType::sampled_image, lean_open_count(b.index, false)});  // (none is there)
    else if (b.kind == LeanBinding::open_table) layout.push_back({b.binding, vc::BindingType::uniform_buffer}), buffers.push_back(&table);
    else if (b.kind == LeanBinding::open_want) layout.push_back({b.binding, vc::BindingType::storage_buffer}), buffers.push_back(&wanted);
    else return bad(std::format("a binding of kind {}", uint32_t(b.kind)));
  }
  const std::vector<uint32_t> push((lean.push_bytes + 3) / 4, 0);
  auto pipe = vc::create(words, "main", layout, lean.push_bytes, vc::kPlainSets, &err);
  if (!pipe) return bad(err);
  if (vc::dispatch(*pipe, buffers, {reinterpret_cast<const uint8_t*>(push.data()), lean.push_bytes}, lean.split, 1, 1, &err, elements) < 0 ||
      !vc::download(to, {reinterpret_cast<uint8_t*>(got.data()), got.size() * 4}, &err))
    return bad(err);
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) {
      const uint32_t x1 = std::min(x + 1, kW - 1), y1 = std::min(y + 1, kH - 1);
      const uint32_t want = texels[y1 * kW + x] | texels[y1 * kW + x1] << 8 | texels[y * kW + x1] << 16 | uint32_t(texels[y * kW + x]) << 24;
      if (got[y * kW + x] != want) return std::printf("%s\n", lean.hlsl.c_str()), bad(std::format("texel {} {}: {:08x}, should be {:08x}", x, y, got[y * kW + x], want));
    }
  std::printf("  ok   gather from an integer image%s: the bits of all 16 footprints, %s sampler\n", found ? " only known at run time" : "", linear ? "linear" : "nearest");
  return 0;
}
// (2026-12-27) The row of a T# in s100..s107 is looked up once for two samples, and again behind a compare, which writes VCC = s106: read from the text, nothing runs.
int run_rows_at_vcc() {
  const auto lookups = [](bool compare, uint32_t base) -> int {
    Asm a;
    a.tsharp(40, 0x1000, 22, 4, 4);
    a.ssharp(72, 2, 0, 0);
    for (uint32_t k = 0; k < 8; ++k) a.vop1("v_mov_b32", 20, 40 + k), a.vop1("v_readfirstlane_b32", base + k, V(20));
    a.vop1("v_cvt_f32_u32", 1, V(0)), a.vop1("v_cvt_f32_u32", 2, V(0));
    a.mimg("image_sample_lz", 3, 1, base, 0x1, 1, 72);
    if (compare) a.vopc("v_cmp_eq_u32", I(3), 0);
    a.mimg("image_sample_lz", 4, 1, base, 0x1, 1, 72);
    a.tsharp(48, 0x2000, 20, 4, 4);
    a.vop2("v_add_f32", 3, V(3), 4);
    a.mimg("image_store", 3, 0, 48, 0x1);
    a.sopp("s_endpgm");
    const Program p = build_program(a.w);
    Layout l;
    l.threads = 32, l.user_sgprs = 0, l.renewed = true;
    if (!p.ok()) return -1;
    const auto plan = descriptor_plan(p, l.user_sgprs, l.wave64);
    if (!plan) return -2;
    LeanFacts facts;
    facts.images.resize(plan->images.size()), facts.samplers.resize(plan->samplers.size());
    for (auto& f : facts.images) f.type = 1, f.select = LeanFacts::kLeanIdentity;
    const LeanProgram lean = emit_lean(p, l, *plan, facts);
    if (!lean.error.empty()) return std::printf("  %s\n", lean.error.c_str()), -3;
    int n = 0;
    for (size_t at = lean.hlsl.find("[numthreads"); (at = lean.hlsl.find("open_shape(open_image(", at)) != lean.hlsl.npos; ++at) ++n;
    return n;
  };
  const int a = lookups(false, 100), b = lookups(true, 100), c = lookups(true, 88);
  const bool ok = a == 1 && b == 2 && c == 1;
  std::printf("  %s the row of a T# at s100: looked up %d time(s) for two samples (1), %d behind a compare (2), at s88 %d (1)\n", ok ? "ok  " : "FAIL", a, b, c);
  return ok ? 0 : 1;
}
// (2026-12-26) LeanFacts::many: every group picks another texture by its number, 512 in all, out of the larger table. The exec347 trees' colours were missing for want of a place; the
// ninth to twelfth bit of an element's number and both buckets of a key have to come through. 8 groups more ask for textures that are not in the table: 0, and a place in the list.
int run_many_images() {
  namespace vc = gdk::hle::vkhost::compute;
  constexpr uint32_t kN = 512, kLost = 8;
  Asm a;
  a.tsharp(40, 0x1000, 22, 1, 1);
  a.sop2("s_lshl_b32", 40, 0, I(8));                      // the T#'s first word: 0x1000 + 256 times the group's number
  a.sop2("s_add_u32", 40, 40, kLit, 0x1000);
  a.tsharp(48, 0x800000, 20, 64, 9);
  a.vop1("v_mov_b32", 1, I(0)), a.vop1("v_mov_b32", 2, I(0));
  a.mimg("image_load", 3, 1, 40, 0x1);
  a.sop2("s_and_b32", 60, 0, kLit, 63), a.sop2("s_lshr_b32", 61, 0, I(6));
  a.vop1("v_mov_b32", 7, 60), a.vop1("v_mov_b32", 8, 61);
  a.mimg("image_store", 3, 7, 48, 0x1);
  a.sopp("s_endpgm");
  const Program p = build_program(a.w);
  Layout l;
  l.threads = 32, l.user_sgprs = 0, l.tgid[0] = true;
  const auto bad = [](const std::string& why) { std::printf("  FAIL 512 textures found at run time: %s\n", why.c_str()); return 1; };
  if (!p.ok()) return bad("does not decode");
  const auto plan = descriptor_plan(p, l.user_sgprs, l.wave64);
  if (!plan || plan->images.size() != 2) return bad("the plan is another");
  const uint32_t in = plan->images[0].stored ? 1 : 0;
  if (!plan->images[in].open || plan->images[1 - in].open) return bad("the plan is another");
  LeanFacts facts;
  facts.images.resize(2), facts.images[1 - in].type = 1, facts.many = true;
  const LeanProgram lean = emit_lean(p, l, *plan, facts);
  if (!lean.error.empty()) return bad(lean.error);
  facts.many = false;
  if (emit_lean(p, l, *plan, facts).hlsl.find("g_open[129]") == std::string::npos) return bad("the ordinary form has another table");
  std::vector<uint32_t> words;
  try {
    const std::array<const wchar_t*, 5> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = ShaderCompiler::spirv_background().compile(lean.hlsl, L"main", L"cs_6_6", args);
    words.resize(spv.size() / 4), std::memcpy(words.data(), spv.data(), words.size() * 4);
  } catch (const std::exception& e) { return bad(std::string(e.what()).substr(0, 400)); }
  std::string err;
  std::vector<vc::Image> from(37);  // (a wrong element shows: 256 is no multiple of 37)
  for (uint32_t j = 0; j < from.size(); ++j) {
    from[j] = vc::make_image(VK_FORMAT_R32_SFLOAT, 1, 1, 1, 0, 4, &err);
    const float v = float(j + 1);
    if (!from[j].image || !vc::upload(from[j], {reinterpret_cast<const uint8_t*>(&v), 4}, &err)) return bad(err);
  }
  auto to = vc::make_image(VK_FORMAT_R32_UINT, 64, 9, 1, 0, 4, &err);
  std::vector<uint32_t> got(64 * 9, 7);
  if (!to.image || !vc::upload(to, {reinterpret_cast<const uint8_t*>(got.data()), got.size() * 4}, &err)) return bad(err);
  const uint32_t bytes = (1 + kLeanManyBuckets + kLeanManyRows) * 16;
  auto table = vc::make_buffer(bytes), wanted = vc::make_buffer(65536);
  if (!table.map || !wanted.map) return bad("no memory");
  auto* const t = static_cast<uint32_t*>(table.map);
  auto* const w = static_cast<uint32_t*>(wanted.map);
  std::memset(w, 0, 65536);
  const auto key_of = [](uint32_t n) { const uint32_t x[8] = {0x1000 + n * 256, 22u << 20, 0, 0xFACu | 9u << 28, 0, 0, 0, 0}; return lean_open_key(x); };
  uint32_t second = 0;
  for (uint32_t salt = 0x9E3779B1u;; salt = (salt * 0x2545F491u + 0x9E3779B9u) | 1u) {  // as lean_many_images() lays it out
    std::memset(t, 0, bytes);
    for (uint32_t k = 0; k < kLeanManyRows; ++k) t[4 * (1 + kLeanManyBuckets + k)] = ~0u;
    std::array<uint8_t, kLeanManyBuckets> used{};
    bool fits = true;
    second = 0;
    for (uint32_t n = 0; n < kN && fits; ++n) {
      const uint32_t key = key_of(n), q = key * salt, x = q >> 24, y = (q >> 16) & 255, c = used[x] <= used[y] ? x : y;
      if (used[c] == 4) { fits = false; break; }
      const uint32_t at = 4 * c + used[c]++;
      second += c != x;
      t[4 + at] = key;
      uint32_t* const r = t + 4 * (1 + kLeanManyBuckets + at);
      r[0] = (n & 255) | (n >> 8) << 28 | 1u << 12, r[1] = 256u | 256u << 16, r[2] = 0;
    }
    t[0] = salt;
    if (fits) break;
  }
  std::vector<vc::Direct> el;
  std::vector<vc::Binding> layout;
  bool has_array = false;
  for (const auto& b : lean.bindings) {
    using T = vc::BindingType;
    const auto image = [&](T kind, VkImageView v) { layout.push_back({b.binding, kind}), el.push_back({b.binding, kind, {}, {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL}}); };
    const auto buffer = [&](T kind, const vc::Buffer& m, uint32_t n) { layout.push_back({b.binding, kind}), el.push_back({b.binding, kind, {m.buffer, m.offset, n}}); };
    if (b.kind == LeanBinding::storage_image) image(T::storage_image, to.view);
    else if (b.kind == LeanBinding::open_table) buffer(T::uniform_buffer, table, bytes);
    else if (b.kind == LeanBinding::open_want) buffer(T::storage_buffer, wanted, 65536);
    else if (b.kind == LeanBinding::open_uints) layout.push_back({b.binding, T::sampled_image, lean_open_count(b.index, true)});
    else if (b.kind == LeanBinding::open_floats) {
      if (lean_open_count(b.index, false) != kN) return bad("the array has another length");
      layout.push_back({b.binding, T::sampled_image, kN}), has_array = true;
      for (uint32_t k = 0; k < kN; ++k) el.push_back({b.binding, T::sampled_image, {}, {VK_NULL_HANDLE, from[k % 37].view, VK_IMAGE_LAYOUT_GENERAL}, k});
    } else return bad(std::format("a binding of kind {}", uint32_t(b.kind)));
  }
  if (!has_array) return bad("no array");
  const std::vector<uint8_t> push(lean.push_bytes, 0);
  auto pipe = vc::create(words, "main", layout, lean.push_bytes, vc::kPlainSets, &err);
  if (!pipe) return bad(err);
  vc::ComputeBatch batch;
  if (!batch.add_direct(*pipe, el, push, (kN + kLost) * lean.split, 1, 1, &err) || !batch.submit(&err) || batch.wait(&err) < 0 || !vc::download(to, {reinterpret_cast<uint8_t*>(got.data()), got.size() * 4}, &err))
    return bad(err);
  uint32_t wrong = 0, asked = 0;
  std::string where;
  for (uint32_t n = 0; n < kN + kLost; ++n) {
    const float v = n < kN ? float(n % 37 + 1) : 0.0f;
    if (got[n] != std::bit_cast<uint32_t>(v) && ++wrong <= 4) where += std::format("; group {}: {:08x}, should be {:08x}", n, got[n], std::bit_cast<uint32_t>(v));
  }
  for (uint32_t k = 0; k < kLeanManyWanted; ++k) if (const uint32_t* const e = w + 4 + 8 * k; e[0]) asked += e[0] >= 0x1000 + kN * 256 && e[0] < 0x1000 + (kN + kLost) * 256 && e[1] == 22u << 20 && e[3] == (0xFACu | 9u << 28);
  if (wrong) return std::printf("%s\n", lean.hlsl.substr(0, 6000).c_str()), bad(std::format("{} of {} wrong{}", wrong, kN + kLost, where));
  if (asked < 5 || !w[0]) return bad(std::format("only {} of the {} missing ones asked for", asked, kLost));
  std::printf("  ok   512 textures found at run time, each in its place (%u in their second bucket, late arrays %d); %u of %u missing ones asked for\n", second, int(pipe->late), asked, kLost);
  return 0;
}
// (2026-12-26) A volume of packed light, as the title has it for the air in the distance and the light inside clouds: written as whole numbers (R32_UINT), sampled as 5-9-9-9 floats, the eight
// texels around the place mixed. The binder gave such volumes a view of whole numbers only, and a sample of those is zero.
int run_packed_volume() {
  namespace vc = gdk::hle::vkhost::compute;
  constexpr int kW = 4, kH = 2, kD = 8;                   // the volume; its sides are powers of two, so that the places are exact
  constexpr uint32_t kX = 8, kY = 4;                      // one texel for each thread
  constexpr float kStep[3] = {0.4375f, 0.4375f, 0.234375f}, kFrom = 0.25f;
  Asm a;
  a.tsharp(40, 0x1000, 132, kW, kH, 4u | 5u << 3 | 6u << 6 | 1u << 9, kD);
  a.tsharp(48, 0x2000, 77, kX, kY);
  a.ssharp(72, 2, 1, 1);                                  // clamp, linear
  a.vop3("v_bfe_u32", 7, V(0), I(0), I(3));
  a.vop3("v_bfe_u32", 8, V(0), I(3), I(2));
  a.vop1("v_cvt_f32_u32", 1, V(7));
  a.vop1("v_cvt_f32_u32", 2, V(8));
  a.vop1("v_cvt_f32_u32", 3, V(0));
  const int side[3] = {kW, kH, kD};
  for (uint32_t k = 0; k < 3; ++k) {
    a.vop2("v_mul_f32", 1 + k, kLit, 1 + k, F(kStep[k] / float(side[k])));
    a.vop2("v_add_f32", 1 + k, kLit, 1 + k, F(kFrom / float(side[k])));
  }
  a.mimg("image_sample_lz", 4, 1, 40, 0x7, 2, 72);
  a.mimg("image_store", 4, 7, 48, 0x7);
  a.sopp("s_endpgm");
  const Program p = build_program(a.w);
  Layout l;
  l.threads = 32, l.user_sgprs = 0;
  const auto bad = [](const std::string& why) { std::printf("  FAIL a volume of packed light: %s\n", why.c_str()); return 1; };
  if (!p.ok()) return bad("does not decode");
  const auto plan = descriptor_plan(p, l.user_sgprs, l.wave64);
  if (!plan || plan->images.size() != 2 || plan->samplers.size() != 1) return bad("the plan is another");
  const uint32_t in = plan->images[0].stored ? 1 : 0;
  if (plan->images[in].dim != 2 || !plan->images[in].sampled) return bad("the plan has no volume that is sampled");
  LeanFacts facts;
  facts.images.resize(2), facts.samplers.resize(1);
  const LeanProgram lean = emit_lean(p, l, *plan, facts);
  if (!lean.error.empty()) return bad(lean.error);
  std::vector<uint32_t> words;
  try {
    const std::array<const wchar_t*, 5> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = ShaderCompiler::spirv_background().compile(lean.hlsl, L"main", L"cs_6_6", args);
    words.resize(spv.size() / 4), std::memcpy(words.data(), spv.data(), words.size() * 4);
  } catch (const std::exception& e) { return bad(std::string(e.what()).substr(0, 400)); }
  std::string err;
  auto from = vc::make_image(VK_FORMAT_R32_UINT, kW, kH, kD, 1, 4, &err), to = vc::make_image(VK_FORMAT_R32G32B32A32_SFLOAT, kX, kY, 1, 0, 16, &err);
  if (!from.image || !to.image) return bad(err);
  std::vector<uint32_t> texels(size_t(kW) * kH * kD);
  for (uint32_t k = 0; k < texels.size(); ++k) texels[k] = (k * 97 + 13) % 512 | (k * 61 + 200) % 512 << 9 | (k * 29 + 77) % 512 << 18 | (13 + k % 5) << 27;
  std::vector<float> got(size_t(kX) * kY * 4, -1.0f);
  if (!vc::upload(from, {reinterpret_cast<const uint8_t*>(texels.data()), texels.size() * 4}, &err) || !vc::upload(to, {reinterpret_cast<const uint8_t*>(got.data()), got.size() * 4}, &err)) return bad(err);
  const VkImageView floats = vc::make_view(from, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, VkComponentMapping{});
  if (!floats) return bad("no view of the volume as floats");
  from.extra_views.push_back({1, floats});  // (destroyed with it)
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  const auto sampler = vc::make_sampler(si);
  std::vector<vc::Binding> layout;
  std::vector<vc::ArrayElement> elements;
  for (const auto& b : lean.bindings) {
    if (b.kind == LeanBinding::storage_image) layout.push_back({b.binding, vc::BindingType::storage_image}), elements.push_back({b.binding, 0, to.view});
    else if (b.kind == LeanBinding::sampled_image) layout.push_back({b.binding, vc::BindingType::sampled_image}), elements.push_back({b.binding, 0, floats});
    else if (b.kind == LeanBinding::sampler) layout.push_back({b.binding, vc::BindingType::sampler}), elements.push_back({b.binding, 0, VK_NULL_HANDLE, sampler.sampler});
    else return bad(std::format("a binding of kind {}", uint32_t(b.kind)));
  }
  const std::vector<uint32_t> push((lean.push_bytes + 3) / 4, 0);
  auto pipe = vc::create(words, "main", layout, lean.push_bytes, vc::kPlainSets, &err);
  if (!pipe) return bad(err);
  if (vc::dispatch(*pipe, {}, {reinterpret_cast<const uint8_t*>(push.data()), lean.push_bytes}, lean.split, 1, 1, &err, elements) < 0 ||
      !vc::download(to, {reinterpret_cast<uint8_t*>(got.data()), got.size() * 4}, &err))
    return bad(err);
  const auto value = [&](int x, int y, int z, uint32_t c) {  // of one texel: each part is n / 512 * 2^(e - 15)
    const uint32_t w = texels[size_t(std::clamp(z, 0, kD - 1)) * kH * kW + size_t(std::clamp(y, 0, kH - 1)) * kW + size_t(std::clamp(x, 0, kW - 1))];
    return std::ldexp(double((w >> (9 * c)) & 511), int(w >> 27) - 24);
  };
  double worst = 0;
  for (uint32_t t = 0; t < kX * kY; ++t) {
    const float at[3] = {float(t % 8) * kStep[0] + kFrom - 0.5f, float(t / 8) * kStep[1] + kFrom - 0.5f, float(t) * kStep[2] + kFrom - 0.5f};
    const int x = int(std::floor(at[0])), y = int(std::floor(at[1])), z = int(std::floor(at[2]));
    const double fx = at[0] - float(x), fy = at[1] - float(y), fz = at[2] - float(z);
    for (uint32_t c = 0; c < 3; ++c) {
      double want = 0, most = 0;
      for (int k = 0; k < 8; ++k) {
        const double v = value(x + (k & 1), y + (k >> 1 & 1), z + (k >> 2), c);
        want += v * (k & 1 ? fx : 1 - fx) * (k >> 1 & 1 ? fy : 1 - fy) * (k >> 2 ? fz : 1 - fz), most = std::max(most, v);
      }
      const double off = std::abs(double(got[t * 4 + c]) - want) / std::max(most, 1e-9);
      worst = std::max(worst, off);
      if (!(off <= 1.0 / 256)) return std::printf("%s\n", lean.hlsl.c_str()), bad(std::format("thread {} part {}: {}, should be {}", t, c, got[t * 4 + c], want));
    }
  }
  std::printf("  ok   a volume of packed light: 32 places between its texels, at most %.4f %% off\n", worst * 100);
  return 0;
}
// (2026-12-26) image_sample of a VOLUME in a compute program: the level comes from the differences inside four neighbouring lanes, along all three axes. Two levels, 10 everywhere and 20
// everywhere. Lanes 4 q ... 4 q + 3, texels of 1/4: q = 0, 1, 2 one texel along x, y, z between the first two (level 0); 3, 4, 5 two texels along x, y, z between the first and the
// third (level 1); 6 no difference (level 0); 7 two texels along z between the first two (level 1). found: the T# is only known at run time. Six lighting programs had no fast form for it.
int run_volume_level(bool found) {
  namespace vc = gdk::hle::vkhost::compute;
  constexpr uint32_t kN = 4, kX = 8, kY = 4;
  Asm a;
  a.tsharp(40, 0x1000, 22, kN, kN, 0xFAC, kN);
  a.sop1("s_mov_b32", 43, kLit, 0xFACu | 10u << 28);      // (3D)
  a.tsharp(48, 0x2000, 20, kX, kY);
  a.ssharp(72, 2, 0, 0);
  if (found) for (uint32_t k = 40; k < 48; ++k) a.vop1("v_mov_b32", 20, k), a.vop1("v_readfirstlane_b32", k, V(20));
  a.vop3("v_bfe_u32", 7, V(0), I(0), I(3));               // the texel this thread stores
  a.vop3("v_bfe_u32", 8, V(0), I(3), I(2));
  a.vop3("v_bfe_u32", 1, V(0), I(0), I(1));
  a.vop3("v_bfe_u32", 2, V(0), I(1), I(1));
  a.vop3("v_bfe_u32", 3, V(0), I(2), I(3));               // q
  const uint32_t one[3] = {0x01, 0x02, 0x04}, two_down[3] = {0x08, 0x10, 0x20}, two_across[3] = {0, 0, 0x80};  // bit q: that axis, in quarters
  for (uint32_t k = 0; k < 3; ++k) {
    const auto part = [&](uint32_t d, uint32_t bits, uint32_t lane, int shift) {
      a.vop1("v_mov_b32", d, kLit, bits);
      a.vop2("v_lshrrev_b32", d, V(3), d);
      a.vop2("v_and_b32", d, V(lane), d);
      if (shift) a.vop2("v_lshlrev_b32", d, I(shift), d);
    };
    part(4, one[k], 1, 0), part(5, two_down[k], 2, 1), part(6, two_across[k], 1, 1);
    a.vop2("v_or_b32", 4, V(4), 5), a.vop2("v_or_b32", 4, V(4), 6);
    a.vop1("v_cvt_f32_u32", 10 + k, V(4));
    a.vop2("v_mul_f32", 10 + k, kLit, 10 + k, F(0.25f)), a.vop2("v_add_f32", 10 + k, kLit, 10 + k, F(0.1f));
  }
  a.mimg("image_sample", 14, 10, 40, 0x1, 2, 72);
  a.vop1("v_cvt_u32_f32", 14, V(14));
  a.mimg("image_store", 14, 7, 48, 0x1);
  a.sopp("s_endpgm");
  const Program p = build_program(a.w);
  Layout l;
  l.threads = 32, l.user_sgprs = 0;
  const std::string what = std::format("the level of a volume from four lanes{}", found ? ", the T# only known at run time" : "");
  const auto bad = [&](const std::string& why) { std::printf("  FAIL %s: %s\n", what.c_str(), why.c_str()); return 1; };
  if (!p.ok()) return bad("does not decode");
  const auto plan = descriptor_plan(p, l.user_sgprs, l.wave64);
  if (!plan || plan->images.size() != 2 || plan->samplers.size() != 1) return bad("the plan is another");
  const uint32_t in = plan->images[0].stored ? 1 : 0;
  if ((plan->images[in].open != 0) != found) return bad("the plan is another");
  LeanFacts facts;
  facts.images.resize(2), facts.samplers.resize(1);
  facts.images[1 - in].type = 1, facts.images[0].select = facts.images[1].select = LeanFacts::kLeanIdentity;
  const LeanProgram lean = emit_lean(p, l, *plan, facts);
  if (!lean.error.empty()) return bad(lean.error);
  std::vector<uint32_t> words;
  try {
    const std::array<const wchar_t*, 5> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = ShaderCompiler::spirv_background().compile(lean.hlsl, L"main", L"cs_6_6", args);
    words.resize(spv.size() / 4), std::memcpy(words.data(), spv.data(), words.size() * 4);
  } catch (const std::exception& e) { return bad(std::string(e.what()).substr(0, 400)); }
  std::string err;
  auto from = vc::make_image(VK_FORMAT_R32_SFLOAT, kN, kN, kN, 1, 4, &err, nullptr, 2), to = vc::make_image(VK_FORMAT_R32_UINT, kX, kY, 1, 0, 4, &err);
  if (!from.image || !to.image) return bad(err);
  std::vector<float> texels(vc::level_offset(from, 2) / 4, 0.0f);
  for (uint32_t level = 0; level < 2; ++level)
    for (size_t k = 0; k < vc::level_bytes(from, level) / 4; ++k) texels[vc::level_offset(from, level) / 4 + k] = level ? 20.0f : 10.0f;
  std::vector<uint32_t> got(kX * kY, 0);
  if (!vc::upload_levels(from, {reinterpret_cast<const uint8_t*>(texels.data()), texels.size() * 4}, &err) || !vc::upload(to, {reinterpret_cast<const uint8_t*>(got.data()), got.size() * 4}, &err)) return bad(err);
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, si.maxLod = 15.0f;
  const auto sampler = vc::make_sampler(si);
  std::vector<vc::Binding> layout;
  std::vector<vc::ArrayElement> elements;
  auto table = vc::make_buffer((1 + kLeanOpenRows) * 16), wanted = vc::make_buffer(65536);  // (as in run_integer_gather)
  if (!table.map || !wanted.map) return bad("no memory");
  std::memset(table.map, 0, (1 + kLeanOpenRows) * 16), std::memset(wanted.map, 0, 65536);
  const uint32_t tsharp[8] = {0x1000, 22u << 20 | 3u << 30, 3u << 14, 0xFACu | 10u << 28, kN - 1, 0, 0, 0}, key = lean_open_key(tsharp);
  auto* const rows = static_cast<uint32_t*>(table.map);
  for (uint32_t k = 0; k < kLeanOpenRows; ++k) rows[4 * (1 + k) + 1] = ~0u;
  rows[0] = 1;
  const uint32_t row[4] = {key, 2u << 12, 256u | 256u << 16, (kN - 1) | (kN - 1) << 16};
  std::copy(row, row + 4, rows + 4 * (1 + (key >> 25)));
  std::vector<const vc::Buffer*> buffers;
  for (const auto& b : lean.bindings) {
    if (b.kind == LeanBinding::storage_image) layout.push_back({b.binding, vc::BindingType::storage_image}), elements.push_back({b.binding, 0, to.view});
    else if (b.kind == LeanBinding::sampled_image) layout.push_back({b.binding, vc::BindingType::sampled_image}), elements.push_back({b.binding, 0, from.view});
    else if (b.kind == LeanBinding::sampler) layout.push_back({b.binding, vc::BindingType::sampler}), elements.push_back({b.binding, 0, VK_NULL_HANDLE, sampler.sampler});
    else if (b.kind == LeanBinding::open_floats) layout.push_back({b.binding, vc::BindingType::sampled_image, lean_open_count(b.index, false)}), elements.push_back({b.binding, 0, from.view});
    else if (b.kind == LeanBinding::open_table) layout.push_back({b.binding, vc::BindingType::uniform_buffer}), buffers.push_back(&table);
    else if (b.kind == LeanBinding::open_want) layout.push_back({b.binding, vc::BindingType::storage_buffer}), buffers.push_back(&wanted);
    else return bad(std::format("a binding of kind {}", uint32_t(b.kind)));
  }
  const std::vector<uint32_t> push((lean.push_bytes + 3) / 4, 0);
  auto pipe = vc::create(words, "main", layout, lean.push_bytes, vc::kPlainSets, &err);
  if (!pipe) return bad(err);
  if (vc::dispatch(*pipe, buffers, {reinterpret_cast<const uint8_t*>(push.data()), lean.push_bytes}, lean.split, 1, 1, &err, elements) < 0 ||
      !vc::download(to, {reinterpret_cast<uint8_t*>(got.data()), got.size() * 4}, &err))
    return bad(err);
  for (uint32_t t = 0; t < kX * kY; ++t) {
    const uint32_t q = t >> 2, want = q == 3 || q == 4 || q == 5 || q == 7 ? 20 : 10;
    if (got[t] != want) return std::printf("%s\n", lean.hlsl.c_str()), bad(std::format("lane {} (four lanes {}): {}, should be {}", t, q, got[t], want));
  }
  std::printf("  ok   %s: one texel, two texels, along each axis and both ways, and none\n", what.c_str());
  return 0;
}
// (2026-12-26) How many registers an operand takes, and that two registers of put-aside scalars side by side are both known as such: "v_readlane_b32_e64" of v62 counted as a read of v63 as well, and a
// compare that writes s63 as a mention of v63. Then every such scalar went through an exchange of the whole wave (pso 52357: 226 of them).
int run_operand_widths() {
  int failed = 0;
  const auto regs = [&](const char* name, std::initializer_list<int> want) {  // the destination, then the sources
    Instruction in;
    in.name = name;
    int k = -1;
    for (const int w : want) {
      if (const uint32_t got = operand_regs(in, k); w && got != uint32_t(w)) std::printf("  FAIL operand widths: %s, operand %d takes %u registers, should be %d\n", name, k, got, w), ++failed;
      ++k;
    }
  };
  regs("v_readlane_b32_e64", {1, 1, 1}), regs("v_writelane_b32_e64", {1, 1, 1}), regs("v_add_co_u32_e64", {1, 1, 1}), regs("v_mbcnt_hi_u32_b32_e64", {1, 1, 1}), regs("v_lshlrev_b16_e64", {1, 1, 1});
  regs("s_mov_b64", {2, 2}), regs("s_and_saveexec_b64", {2, 2}), regs("s_lshr_b64", {2, 2, 1}), regs("s_bfe_u64", {2, 2, 1}), regs("s_bfm_b64", {2, 1, 1}), regs("s_bcnt1_i32_b64", {1, 2}), regs("s_flbit_i32_i64", {1, 2});
  regs("s_bitreplicate_b64_b32", {2, 1}), regs("s_cselect_b64", {2, 2, 2}), regs("s_bitcmp1_b64", {0, 2, 1}), regs("v_lshrrev_b64", {2, 1, 2}), regs("v_lshlrev_b64_e64", {2, 1, 2}), regs("v_mad_u64_u32", {2, 1, 1, 2});
  regs("v_cmp_eq_u64", {0, 2, 2}), regs("v_cmp_class_f64", {0, 2, 1}), regs("v_cvt_f32_f64", {1, 2}), regs("v_cvt_f64_i32", {2, 1}), regs("v_add_f64_e64", {2, 2, 2}), regs("v_ldexp_f64", {2, 2, 1}), regs("v_mul_lo_u32", {1, 1, 1});
  Asm a;
  a.tsharp(48, 0x2000, 20, 8, 4);
  a.sop1("s_mov_b32", 5, kLit, 0x1234u), a.sop1("s_mov_b32", 6, kLit, 0x4321u);
  a.vop3("v_writelane_b32_e64", 62, 5, I(4)), a.vop3("v_writelane_b32_e64", 63, 6, I(9));
  a.vop3("v_cmp_eq_f32", 63, V(0), I(0)), a.vop3("v_cmp_eq_f32", 62, V(0), I(0));      // (writes s63, s62)
  a.sop1("s_mov_b32", 5, I(0)), a.sop1("s_mov_b32", 6, I(0));
  a.vop3("v_readlane_b32_e64", 7, V(62), I(4)), a.vop3("v_readlane_b32_e64", 8, V(63), I(9));
  a.sop2("s_add_u32", 9, 7, 8);
  a.vop3("v_bfe_u32", 7, V(0), I(0), I(3)), a.vop3("v_bfe_u32", 8, V(0), I(3), I(2));
  a.vop1("v_mov_b32", 14, 9);
  a.mimg("image_store", 14, 7, 48, 0x1);
  a.sopp("s_endpgm");
  const Program p = build_program(a.w);
  Layout l;
  l.threads = 32, l.user_sgprs = 0, l.renewed = true;
  if (!p.ok()) return std::printf("  FAIL put-aside scalars: does not decode\n"), failed + 1;
  const auto plan = descriptor_plan(p, l.user_sgprs, l.wave64);
  LeanFacts facts;
  facts.images.resize(plan ? plan->images.size() : 0);
  for (auto& im : facts.images) im.type = 1, im.select = LeanFacts::kLeanIdentity;
  const LeanProgram lean = plan ? emit_lean(p, l, *plan, facts) : LeanProgram{};
  if (!plan || !lean.error.empty()) std::printf("  FAIL put-aside scalars: %s\n", plan ? lean.error.c_str() : "no plan"), ++failed;
  else if (lean.hlsl.find("wave_read(") != std::string::npos || lean.hlsl.find("GroupMemoryBarrier") != std::string::npos) std::printf("%s\n  FAIL put-aside scalars go through the whole wave\n", lean.hlsl.c_str()), ++failed;
  if (!failed) std::printf("  ok   operand widths of 24 instructions; scalars put aside in two registers side by side are each lane's own\n");
  return failed;
}
// (2026-12-26) image_gather4_l past the edges of an image, by the S#'s address mode (CLAMP_X and CLAMP_Y): 6 the border colour (0), 2 the last texel, 0 wrapped, 1 mirrored, 3 mirrored
// once. The fast form took the last texel whatever the S# said: the culling of bodies (story pso 52514..52525, border) lost 3 of 1,464 pieces. found: the S# is only known at run time.
int run_gather_edges(uint32_t mode, bool found) {
  namespace vc = gdk::hle::vkhost::compute;
  constexpr int kN = 4;                                   // the image: 4 x 4, 1 + x + 4 y
  constexpr uint32_t kX = 8, kY = 4;                      // one texel for each thread
  Asm a;
  a.tsharp(40, 0x1000, 22, kN, kN);
  a.tsharp(48, 0x2000, 20, kX, kY);
  a.ssharp(72, mode, 0, 0);
  if (found) for (uint32_t k = 72; k < 76; ++k) a.vop1("v_mov_b32", 20, k), a.vop1("v_readfirstlane_b32", k, V(20));
  a.vop3("v_bfe_u32", 7, V(0), I(0), I(3));
  a.vop3("v_bfe_u32", 8, V(0), I(3), I(2));
  a.vop2("v_lshlrev_b32", 9, I(1), 8);
  a.vop1("v_cvt_f32_u32", 1, V(7));
  a.vop1("v_cvt_f32_u32", 2, V(9));
  for (uint32_t k = 1; k < 3; ++k) {                      // the footprint begins at (x - 2, 2 y - 2): (that + 0.75) / 4
    a.vop2("v_add_f32", k, kLit, k, F(-1.25f));
    a.vop2("v_mul_f32", k, kLit, k, F(0.25f));
  }
  a.vop1("v_mov_b32", 3, I(0));                           // LOD 0
  a.mimg("image_gather4_l", 3, 1, 40, 0x1, 1, 72);
  for (uint32_t k = 0; k < 4; ++k) a.vop1("v_cvt_u32_f32", 3 + k, V(3 + k));
  for (uint32_t k = 1; k < 4; ++k) {
    a.vop2("v_lshlrev_b32", 3 + k, I(int(8 * k)), 3 + k);
    a.vop2("v_or_b32", 3, V(3), 3 + k);
  }
  a.mimg("image_store", 3, 7, 48, 0x1);
  a.sopp("s_endpgm");
  const Program p = build_program(a.w);
  Layout l;
  l.threads = 32, l.user_sgprs = 0;
  const std::string what = std::format("gather past the edges, address mode {}{}", mode, found ? ", the S# only known at run time" : "");
  const auto bad = [&](const std::string& why) { std::printf("  FAIL %s: %s\n", what.c_str(), why.c_str()); return 1; };
  if (!p.ok()) return bad("does not decode");
  const auto plan = descriptor_plan(p, l.user_sgprs, l.wave64);
  if (!plan || plan->images.size() != 2 || plan->samplers.size() != 1 || plan->samplers[0].open != found) return bad("the plan is another");
  const uint32_t in = plan->images[0].stored ? 1 : 0;
  LeanFacts facts;
  facts.images.resize(2), facts.samplers.resize(1);
  facts.images[1 - in].type = 1, facts.images[0].select = facts.images[1].select = LeanFacts::kLeanIdentity;
  const LeanProgram lean = emit_lean(p, l, *plan, facts);
  if (!lean.error.empty()) return bad(lean.error);
  std::vector<uint32_t> words;
  try {
    const std::array<const wchar_t*, 5> args = {L"-spirv", L"-fspv-target-env=vulkan1.3", L"-O3", L"-denorm", L"ftz"};
    const auto spv = ShaderCompiler::spirv_background().compile(lean.hlsl, L"main", L"cs_6_6", args);
    words.resize(spv.size() / 4), std::memcpy(words.data(), spv.data(), words.size() * 4);
  } catch (const std::exception& e) { return bad(std::string(e.what()).substr(0, 400)); }
  std::string err;
  auto from = vc::make_image(VK_FORMAT_R32_SFLOAT, kN, kN, 1, 0, 4, &err), to = vc::make_image(VK_FORMAT_R32_UINT, kX, kY, 1, 0, 4, &err);
  if (!from.image || !to.image) return bad(err);
  std::vector<float> texels(kN * kN);
  for (size_t k = 0; k < texels.size(); ++k) texels[k] = float(k + 1);
  std::vector<uint32_t> got(kX * kY, 0);
  if (!vc::upload(from, {reinterpret_cast<const uint8_t*>(texels.data()), texels.size() * 4}, &err) || !vc::upload(to, {reinterpret_cast<const uint8_t*>(got.data()), got.size() * 4}, &err)) return bad(err);
  std::vector<vc::Binding> layout;
  std::vector<vc::ArrayElement> elements;
  for (const auto& b : lean.bindings) {
    if (b.kind == LeanBinding::storage_image) layout.push_back({b.binding, vc::BindingType::storage_image}), elements.push_back({b.binding, 0, to.view});
    else if (b.kind == LeanBinding::sampled_image) layout.push_back({b.binding, vc::BindingType::sampled_image}), elements.push_back({b.binding, 0, from.view});
    else return bad(std::format("a binding of kind {}", uint32_t(b.kind)));
  }
  const std::vector<uint32_t> push((lean.push_bytes + 3) / 4, 0);
  auto pipe = vc::create(words, "main", layout, lean.push_bytes, vc::kPlainSets, &err);
  if (!pipe) return bad(err);
  if (vc::dispatch(*pipe, {}, {reinterpret_cast<const uint8_t*>(push.data()), lean.push_bytes}, lean.split, 1, 1, &err, elements) < 0 ||
      !vc::download(to, {reinterpret_cast<uint8_t*>(got.data()), got.size() * 4}, &err))
    return bad(err);
  const auto place = [&](int c) {  // worked out step by step, not as the program does it; -1: outside
    if (mode == 6) return c < 0 || c >= kN ? -1 : c;
    if (mode == 0) { while (c < 0) c += kN; while (c >= kN) c -= kN; return c; }
    if (mode == 1) { while (c < 0 || c >= kN) c = c < 0 ? -1 - c : 2 * kN - 1 - c; return c; }
    if (mode == 3 && c < 0) c = -1 - c;
    return c < 0 ? 0 : c >= kN ? kN - 1 : c;
  };
  const auto texel = [&](int x, int y) { return place(x) < 0 || place(y) < 0 ? 0u : uint32_t(1 + place(x) + kN * place(y)); };
  for (int y = 0; y < int(kY); ++y)
    for (int x = 0; x < int(kX); ++x) {
      const int x0 = x - 2, y0 = 2 * y - 2;
      const uint32_t want = texel(x0, y0 + 1) | texel(x0 + 1, y0 + 1) << 8 | texel(x0 + 1, y0) << 16 | texel(x0, y0) << 24, is = got[size_t(y) * kX + size_t(x)];
      if (is != want) return std::printf("%s\n", lean.hlsl.c_str()), bad(std::format("thread {} {}: {:08x}, should be {:08x}", x, y, is, want));
    }
  std::printf("  ok   %s: 32 footprints\n", what.c_str());
  return 0;
}
