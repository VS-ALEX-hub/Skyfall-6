// selftest_recorder.inl (2026-12-26): the recording thread (hle/vkhost/recorder.h), without it and with it. Included by selftest_vk.cpp.
namespace rec = hle::vkhost::recorder;

// The line alone. Two threads give 20,000 items with up to 3,000 words each; the first one holds the recording thread up, so the ring fills and goes round many times. Every item in its giver's order,
// whole, on the recording thread; reach() returns behind the item it was asked for.
void recording_line() {
  struct Seen {
    std::array<std::atomic<uint32_t>, 2> next{};
    std::atomic<uint32_t> wrong{0}, early{0};
  } seen;
  std::atomic<bool> go{false};
  rec::post(rec::Kind::other, [&] { while (!go) Sleep(1); });
  std::thread late([&] { Sleep(50), go = true; });
  constexpr uint32_t kItems = 10000;
  const auto give = [&](uint32_t who) {
    std::vector<uint32_t> w;
    uint32_t x = 77 + who;
    for (uint32_t k = 0; k < kItems; ++k) {
      x = x * 1664525u + 1013904223u;
      w.resize((x >> 9) % 3001);
      for (size_t i = 0; i < w.size(); ++i) w[i] = x + uint32_t(i);
      const uint64_t n = rec::post(rec::Kind::other, [&seen, who, k, x, size = w.size()](std::span<const uint32_t> got) {
        bool good = rec::here() && seen.next[who].load() == k && got.size() == size;
        for (size_t i = 0; good && i < got.size(); ++i) good = got[i] == x + uint32_t(i);
        seen.wrong += !good, seen.next[who] = k + 1;
      }, std::span<const uint32_t>(w));
      if (k % 500 == 499) rec::reach(n, rec::Why::asked, who ? 0 : rec::kLookUs), seen.early += seen.next[who].load() <= k;
    }
  };
  std::thread other([&] { give(1); });
  give(0), other.join(), late.join();
  rec::drain(rec::Why::asked);
  expect(!seen.wrong && !seen.early && seen.next[0] == kItems && seen.next[1] == kItems,
         std::format("recording thread: {} + {} items of two threads, whole and in order ({} wrong, {} waits that ended early)", seen.next[0].load(), seen.next[1].load(), seen.wrong.load(), seen.early.load()));
}

struct RecordingTools {
  std::unique_ptr<vk::compute::Pipeline> step, brush;
  std::string err;
  RecordingTools() {
    namespace vc = hle::vkhost::compute;
    const auto text = [&](const char* t, const wchar_t* target) {
      std::vector<uint32_t> w;
      try {
        const auto b = gfx::ShaderCompiler::spirv().compile(t, L"main", target, {});
        w.resize(b.size() / 4), std::memcpy(w.data(), b.data(), w.size() * 4);
      } catch (const std::exception& e) {
        err = e.what();
      }
      return w;
    };
    // On a tile of 8 x 8 of a field of 64 x 64: every step needs what the steps before it left, in the buffer, the image and the picture.
    const auto cs = text("struct P { uint kind, value, x, y; }; [[vk::push_constant]] P p;\n[[vk::binding(0)]] RWByteAddressBuffer cells;\n"
                         "[[vk::binding(1)]] [[vk::image_format(\"r32ui\")]] RWTexture2D<uint> board;\n[[vk::binding(2)]] Texture2D<float4> paint;\n"
                         "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {\n  uint2 at = uint2(p.x, p.y) + id.xy; uint c = (at.y * 64u + at.x) * 4u;\n"
                         "  if (p.kind == 0u) cells.Store(c, cells.Load(c) * 5u + p.value);\n  else if (p.kind == 1u) board[at] = board[at] * 3u + cells.Load(c) + p.value;\n"
                         "  else { uint4 q = uint4(paint.Load(int3(at, 0)) * 255.0 + 0.5); cells.Store(c, cells.Load(c) * 7u + (q.x | q.y << 8 | q.z << 16 | q.w << 24)); }\n}\n", L"cs_6_6");
    const auto vs = text("float4 main(uint v : SV_VertexID) : SV_Position { return float4(v == 1u ? 3.0 : -1.0, v == 2u ? 3.0 : -1.0, 0.5, 1.0); }", L"vs_6_6");
    const auto ps = text("[[vk::binding(0)]] ByteAddressBuffer cells;\n[[vk::binding(3)]] ByteAddressBuffer own;\nfloat4 main(float4 pos : SV_Position) : SV_Target0 {\n"
                         "  uint c = cells.Load((uint(pos.y) * 64u + uint(pos.x)) * 4u) * 3u + own.Load(0u);\n  return float4(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u, c >> 24) / 255.0; }", L"ps_6_6");
    if (cs.empty() || vs.empty() || ps.empty()) return;
    using T = vc::BindingType;
    step = vc::create(cs, "main", {{0, T::storage_buffer}, {1, T::storage_image}, {2, T::sampled_image}}, 16, vc::kPlainSets, &err);
    brush = vc::create_graphics(vs, ps, {{0, T::storage_buffer}, {3, T::storage_buffer}}, VK_FORMAT_R8G8B8A8_UNORM, &err, {}, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, nullptr,
                                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, {}, nullptr, true);
  }
};
// The field on the GPU, and as the processor reckons it.
struct RecordingField {
  static constexpr uint32_t kSide = 64, kAll = kSide * kSide;
  vk::compute::Buffer cells = vk::compute::make_buffer(kAll * 4), own = vk::compute::make_buffer(256 * 4096);
  vk::compute::Image board, paint;
  std::vector<uint32_t> c = std::vector<uint32_t>(kAll), b = std::vector<uint32_t>(kAll), p = std::vector<uint32_t>(kAll);
  std::string err;
  bool ok = false;
  uint32_t owned = 0;
  RecordingField() {
    namespace vc = hle::vkhost::compute;
    board = vc::make_image(VK_FORMAT_R32_UINT, kSide, kSide, 1, 0, 4, &err), paint = vc::make_color_target(VK_FORMAT_R8G8B8A8_UNORM, kSide, kSide, 4, &err);
    const std::vector<uint8_t> zeros(kAll * 4);
    ok = cells.map && own.map && board.image && paint.image && vc::upload(board, zeros, &err) && vc::upload(paint, zeros, &err);
    if (cells.map) std::memset(cells.map, 0, kAll * 4);
  }
  template <class F> static void tile(uint32_t x, uint32_t y, F&& f) { for (uint32_t k = 0; k < 64; ++k) f((y + k / 8) * kSide + x + k % 8); }
  bool step(vk::compute::ComputeBatch& to, const vk::compute::Pipeline& pipe, uint32_t kind, uint32_t value, uint32_t x, uint32_t y) {
    namespace vc = hle::vkhost::compute;
    const std::array<vc::Direct, 3> bound = {vc::Direct{0, vc::BindingType::storage_buffer, {cells.buffer, cells.offset, kAll * 4}},
                                             {1, vc::BindingType::storage_image, {}, {VK_NULL_HANDLE, board.view, VK_IMAGE_LAYOUT_GENERAL}},
                                             {2, vc::BindingType::sampled_image, {}, {VK_NULL_HANDLE, paint.view, VK_IMAGE_LAYOUT_GENERAL}}};
    const uint32_t push[4] = {kind, value, x, y};
    if (!to.add_direct(pipe, bound, {reinterpret_cast<const uint8_t*>(push), 16}, 1, 1, 1, &err, 930 + kind)) return false;
    tile(x, y, [&](uint32_t i) { if (kind == 0) c[i] = c[i] * 5 + value; else if (kind == 1) b[i] = b[i] * 3 + c[i] + value; else c[i] = c[i] * 7 + p[i]; });
    return true;
  }
  bool draw(vk::compute::Batch& to, const vk::compute::Pipeline& pipe, uint32_t value, uint32_t x, uint32_t y, bool listed, bool counts = true) {
    namespace vc = hle::vkhost::compute;
    const VkDeviceSize at = own.offset + VkDeviceSize(owned++ % 4096) * 256;
    std::memcpy(static_cast<uint8_t*>(own.map) + (at - own.offset), &value, 4);
    const std::array<vc::Direct, 2> bound = {vc::Direct{0, vc::BindingType::storage_buffer, {cells.buffer, cells.offset, kAll * 4}}, {3, vc::BindingType::storage_buffer, {own.buffer, at, 16}}};
    const uint32_t list[3] = {2, 0, 1};
    const VkRect2D sc{{int32_t(x), int32_t(y)}, {8, 8}};
    to.direct(bound);
    if (!to.draw(pipe, {}, paint, 3, listed ? std::span<const uint32_t>(list) : std::span<const uint32_t>(), nullptr, {}, &err, &sc)) return false;
    if (counts) tile(x, y, [&](uint32_t i) { p[i] = c[i] * 3 + value; });
    return true;
  }
  // How many words of each are not what they should be.
  std::array<uint32_t, 3> wrong() {
    namespace vc = hle::vkhost::compute;
    std::array<uint32_t, 3> n = {kAll, kAll, kAll};
    std::vector<uint32_t> back(kAll);
    const auto unlike = [&](const std::vector<uint32_t>& want) { uint32_t d = 0; for (uint32_t i = 0; i < kAll; ++i) d += back[i] != want[i]; return d; };
    const std::span<uint8_t> bytes(reinterpret_cast<uint8_t*>(back.data()), kAll * 4);
    std::memcpy(back.data(), cells.map, kAll * 4), n[0] = unlike(c);
    if (vc::download(board, bytes, &err)) n[1] = unlike(b);
    if (vc::download(paint, bytes, &err)) n[2] = unlike(p);
    return n;
  }
};
// 2,400 steps in mixed order, sent as the replay sends them: a draw batch before the next dispatch, a dispatch batch before the next draw, several of both on their way.
void recording_mixed(const RecordingTools& t, bool thread, std::array<std::vector<uint32_t>, 3>& result) {
  namespace vc = hle::vkhost::compute;
  rec::force(thread);
  const auto before = rec::totals();
  RecordingField f;
  constexpr uint32_t kSteps = 2400;
  uint32_t draws = 0, dispatches = 0, others = 0, looks = 0, late = 0, stamped = 0, stamps_back = 0, missing = 0;
  const auto t0 = std::chrono::steady_clock::now();
  bool ok = f.ok;
  {
    vc::ComputeBatch steps;
    std::unique_ptr<vc::Batch> brush;
    std::deque<std::unique_ptr<vc::Batch>> flying;
    std::vector<uint32_t> touched;  // tiles since the last barrier of "the title's"
    const auto let = [&](size_t keep) {
      for (; flying.size() > keep; flying.pop_front()) {
        ok = ok && flying.front()->wait(&f.err) >= 0;
        uint32_t none = 0;
        stamps_back += uint32_t(flying.front()->title_timestamp_results(&none).size()), missing += none;
      }
    };
    const auto send_draws = [&] {
      if (!brush) return;
      ok = ok && brush->submit_async(&f.err), flying.push_back(std::move(brush)), let(6);
    };
    const auto send_steps = [&] { ok = ok && steps.submit(&f.err), touched.clear(); };
    const auto open = [&]() -> vc::Batch& {
      if (steps.pending()) send_steps();
      if (!brush) brush = std::make_unique<vc::Batch>();
      return *brush;
    };
    uint32_t x = 20261226;
    const auto rnd = [&](uint32_t n) { x ^= x << 13, x ^= x >> 17, x ^= x << 5; return (x >> 4) % n; };
    for (uint32_t k = 0; k < kSteps && ok; ++k) {
      const uint32_t what = rnd(1000), value = rnd(1u << 27) * 31 + k, at_x = rnd(8) * 8, at_y = rnd(8) * 8, tile = at_y + at_x / 8;
      if (what < 450) {
        ok = f.draw(open(), *t.brush, value, at_x, at_y, what % 3 == 0), ++draws;
        if (what % 50 == 7) brush->break_pass();
        if (what % 25 == 3) ok = ok && brush->write_title_timestamp(0x1000 + 8 * k, &f.err), ++stamped;
      } else if (what < 960) {
        send_draws();
        if (steps.pending() >= vc::ComputeBatch::most_pending() || !steps.direct_sets_left()) send_steps();
        const bool ordered = std::find(touched.begin(), touched.end(), tile) != touched.end() || touched.size() > 20;  // else it may run beside those before it
        if (ordered) touched.clear();
        touched.push_back(tile);
        steps.title_dispatch(ordered);
        ok = f.step(steps, *t.step, rnd(3), value, at_x, at_y), ++dispatches;
        if (what % 90 == 5) {  // a read by the processor in between: what was sent is there
          send_steps();
          ok = ok && steps.wait_ticket(steps.last_ticket(), &f.err) >= 0, ++looks;
          late += std::memcmp(f.cells.map, f.c.data(), f.c.size() * 4) != 0 || !steps.ticket_done(steps.last_ticket());
        }
      } else if (what < 975) {
        send_draws(), touched.clear(), ++others;
        const uint32_t two[2] = {value, ~value}, at = rnd(f.kAll / 2) * 2, row = rnd(64) * 64, other = (row + 64 + rnd(62) * 64) % f.kAll;
        if (what % 3 == 0) ok = steps.add_update(f.cells.buffer, f.cells.offset + at * 4, two, 8, &f.err), f.c[at] = two[0], f.c[at + 1] = two[1];
        else if (what % 3 == 1) ok = steps.add_fill(f.cells.buffer, f.cells.offset + row * 4, 256, value, &f.err), std::fill_n(f.c.begin() + row, 64, value);
        else ok = steps.add_copy(f.cells.buffer, f.cells.offset + row * 4, f.cells.buffer, f.cells.offset + other * 4, 256, &f.err), std::copy_n(f.c.begin() + row, 64, f.c.begin() + other);
      } else if (what < 990) {
        const uint32_t bytes = value | 0x01000000u;
        const float colour[4] = {float(bytes & 255) / 255.0f, float((bytes >> 8) & 255) / 255.0f, float((bytes >> 16) & 255) / 255.0f, float(bytes >> 24) / 255.0f};
        ok = open().clear_image(f.paint, colour, &f.err), std::fill(f.p.begin(), f.p.end(), bytes), ++others;
      } else {  // a whole picture, in a batch or past the line (which must then be empty)
        for (uint32_t i = 0; i < f.kAll; ++i) f.p[i] = value + i * 257, f.b[i] = what & 1 ? value * 3 + i : f.b[i];
        vc::Buffer staging = vc::make_buffer(f.kAll * 4);
        std::memcpy(staging.map, f.p.data(), f.kAll * 4);
        ok = open().copy_to_image(f.paint, std::move(staging), &f.err), ++others;
        send_draws();
        if (what & 1) ok = ok && vc::upload(f.board, {reinterpret_cast<const uint8_t*>(f.b.data()), f.kAll * 4}, &f.err);
      }
    }
    send_draws(), send_steps(), let(0);
    ok = ok && steps.wait(&f.err) >= 0;
  }
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  const auto wrong = f.wrong();
  const auto after = rec::totals();
  const bool there = thread ? after.items - before.items >= draws + dispatches : after.items == before.items;
  expect(ok && !wrong[0] && !wrong[1] && !wrong[2] && !late && stamps_back == stamped && !missing && there && after.left_out == before.left_out,
         std::format("{} recording thread: {} draws, {} dispatches and {} other commands in mixed order in {:.0f} ms: {} + {} + {} of 3 x 4,096 words wrong; {} reads in between, {} too early; {} of {} time stamps; "
                     "{} items{}", thread ? "with the" : "without a", draws, dispatches, others, ms, wrong[0], wrong[1], wrong[2], looks, late, stamps_back, stamped, after.items - before.items, f.err.empty() ? "" : ": " + f.err));
  result = {std::move(f.c), std::move(f.b), std::move(f.p)};
}
// What fails while it is recorded: a descriptor set, a submission. Without the thread the call says so; with it the log does, the rest is drawn, and nobody waits for ever.
void recording_failures(const RecordingTools& t, bool thread) {
  namespace vc = hle::vkhost::compute;
  rec::force(thread);
  const uint64_t left = rec::totals().left_out;
  RecordingField f;
  bool ok = f.ok;
  std::string told;
  {
    vc::Batch b;
    ok = ok && f.draw(b, *t.brush, 0x11111111, 0, 0, false);
    rec::drain(rec::Why::asked), rec::fail_next(rec::Fail::set);
    const bool second = f.draw(b, *t.brush, 0x22222222, 8, 0, false, false);
    rec::drain(rec::Why::asked);
    ok = ok && f.draw(b, *t.brush, 0x33333333, 16, 0, true) && second == thread && b.submit_async(&f.err) && b.wait(&f.err) >= 0 && b.over();
    if (rec::totals().left_out != left + thread) told += " a set;";
    rec::fail_next(rec::Fail::queue);
    vc::Batch lost;
    ok = ok && f.draw(lost, *t.brush, 0x44444444, 24, 0, false, false);
    const bool sent = lost.submit_async(&f.err);
    ok = ok && sent == thread && lost.wait(&f.err) >= 0 && lost.over();
    vc::Batch last;
    ok = ok && f.draw(last, *t.brush, 0x55555555, 32, 0, false) && last.submit_async(&f.err) && last.wait(&f.err) >= 0;
  }
  if (!ok) told += " draws: " + f.err + ";";
  {
    vc::ComputeBatch steps;
    const auto kept = f.c;
    ok = ok && f.step(steps, *t.step, 0, 7, 0, 0);
    rec::fail_next(rec::Fail::queue);
    const bool sent = steps.submit(&f.err);
    ok = ok && sent == thread && steps.wait(&f.err) >= 0 && !steps.in_flight() && steps.ticket_done(steps.last_ticket());
    f.c = kept;  // nothing of it ran
    ok = ok && f.step(steps, *t.step, 0, 9, 8, 0);
    rec::drain(rec::Why::asked), rec::fail_next(rec::Fail::set);
    const auto before = f.c;
    const bool second = f.step(steps, *t.step, 0, 11, 16, 0);
    rec::drain(rec::Why::asked), f.c = before;
    ok = ok && second == thread && f.step(steps, *t.step, 0, 13, 24, 0) && steps.flush(&f.err) >= 0;
    if (!ok) told += " dispatches: " + f.err + ";";
  }
  const auto wrong = f.wrong();
  const uint64_t more = rec::totals().left_out - left;
  expect(ok && told.empty() && !wrong[0] && !wrong[1] && !wrong[2] && more == (thread ? 2u : 0u),
         std::format("{} recording thread: a draw, a dispatch and two submissions that fail are left out, all else is there ({} + {} + {} words wrong, {} told in the log){}", thread ? "with the" : "without a", wrong[0],
                     wrong[1], wrong[2], more, told));
}
void recording_thread() {
  if (!vk::info().graphics) return;
  RecordingTools t;
  expect(t.step && t.brush, "recording thread: the test's programs" + (t.err.empty() ? "" : ": " + t.err.substr(0, 300)));
  if (t.step && t.brush) {
    std::array<std::vector<uint32_t>, 3> without, with;
    recording_mixed(t, false, without), recording_mixed(t, true, with);
    expect(without == with, "recording thread: both ways the same bytes");
    recording_failures(t, false), recording_failures(t, true);
  }
  rec::force(1);
  recording_line();
  {  // a batch let go with items still in the line, and one that nothing was sent of
    namespace vc = hle::vkhost::compute;
    RecordingField f;
    std::atomic<bool> go{false};
    std::thread late([&] { Sleep(20), go = true; });
    rec::post(rec::Kind::other, [&] { while (!go) Sleep(1); });
    bool ok = f.ok && t.brush;
    if (ok) {
      vc::Batch b;
      for (uint32_t k = 0; ok && k < 20; ++k) ok = f.draw(b, *t.brush, k, 0, 0, false, false);
    }
    late.join();
    expect(ok && f.wrong() == std::array<uint32_t, 3>{}, "recording thread: a batch that goes unsent waits for its items, and draws nothing");
  }
  rec::force(-1);
}
