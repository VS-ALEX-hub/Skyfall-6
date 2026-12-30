#include <cctype>
#include <algorithm>
#include <map>
#include <filesystem>
// lifter_selftest: GFX10.3 decoder and CFG against hand-assembled encodings (bit layouts from
// the RDNA2 ISA reference, computed independently of the generated opcode table).

#include "common/blake3.h"
#include "common/inflate.h"
#include "lifter/console_lifter.h"
#include "lifter/gfx10_cfg.h"
#include "lifter/gfx10_exec.h"
#include "lifter/gfx10_format.h"
#include "lifter/gfx10_isa.h"

#include "lifter/gfx10_sem.h"

#include <immintrin.h>

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <vector>

using namespace gdk::lifter::gfx10;

namespace {
int g_failures = 0;
void expect(bool ok, const std::string& what) {
  std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

void one(std::vector<uint32_t> words, const char* want_name, int want_dwords, const char* want_text = nullptr) {
  auto d = decode(words, 0);
  if (!d.instruction) {
    expect(false, std::string(want_name) + ": did not decode");
    return;
  }
  const auto& in = *d.instruction;
  std::string text = in.disassemble();
  bool ok = in.name && std::string(in.name) == want_name && in.dwords == want_dwords &&
            (!want_text || text == want_text);
  expect(ok, std::format("{:<22} {} dword(s): {}", want_name, int(in.dwords), text));
}
}  // namespace

std::vector<uint8_t> unhex(const char* s) {
  std::vector<uint8_t> out;
  for (; s[0] && s[1]; s += 2) out.push_back(uint8_t(std::stoul(std::string(s, 2), nullptr, 16)));
  return out;
}

// Vectors made with Python's zlib.compress (stored, fixed-Huffman and dynamic-Huffman blocks).
void inflate_tests() {
  std::printf("zlib inflate\n");
  struct Case {
    const char* name;
    const char* hex;
    std::string want;
  };
  std::string big;
  for (int r = 0; r < 3; ++r)
    for (int b = 0; b < 256; ++b) big += char(b);
  for (int r = 0; r < 20; ++r) big += "the quick brown fox jumps over the lazy dog ";
  std::string abc;
  for (int r = 0; r < 9; ++r) abc += "abc";
  const Case cases[] = {
      {"stored block", "7801011b00e4ff61626361626361626361626361626361626361626361626361626390bd0a57", abc},
      {"fixed Huffman", "78dacb48cdc9c957c8c020cbf38b725200a38a0af9", "hello hello hello hello world"},
      {"dynamic Huffman",
       "78da6360646266616563e7e0e4e2e6e1e5e3171014121611151397909492969195935750545256515553d7d0d4d2d6d1d5d33730343236313533b7b0"
       "b4b2b6b1b5b37770747276717573f7f0f4f2f6f1f5f30f080c0a0e090d0b8f888c8a8e898d8b4f484c4a4e494d4bcfc8cccacec9cdcb2f282c2a2e29"
       "2d2bafa8acaaaea9adab6f686c6a6e696d6befe8eceaeee9edeb9f3071d2e42953a74d9f3173d6ec3973e7cd5fb070d1e2254b972d5fb172d5ea356b"
       "d7addfb071d3e62d5bb76ddfb173d7ee3d7bf7ed3f70f0d0e123478f1d3f71f2d4e93367cf9dbf70f1d2e52b57af5dbf71f3d6ed3b77efdd7ff0f0d1"
       "e3274f9f3d7ff1f2d5eb376fdfbdfff0f1d3e72f5fbf7dfff1f3d7ef3f7ffffd6718f5ff88f67f4946aa4261696672b64252517e799e425a7e854256"
       "696e41b1427e596a9102483a27b1aa5221253f5d6154eda8da51b594a905006fe8c093",
       big},
  };
  for (const auto& c : cases) {
    auto in = unhex(c.hex);
    const size_t n = in.size();
    in.push_back(0xAA);  // trailing data after the stream must be left alone
    auto r = gdk::zlib_inflate(in);
    const bool ok = r && r->consumed == n && std::string(r->bytes.begin(), r->bytes.end()) == c.want;
    expect(ok, std::format("{}: {} bytes in, {} out", c.name, n, r ? r->bytes.size() : 0));
    in[n - 1] ^= 1;  // damage the Adler-32
    expect(!gdk::zlib_inflate(in), std::format("{}: a bad checksum is refused", c.name));
  }
}

// BLAKE3: the empty input and "abc". Multi-chunk inputs are checked against VIctory's capture
// file names (made by the reference implementation) by `gdkcompat shader-inventory`.
void blake3_tests() {
  std::printf("blake3\n");
  auto hex = [](const std::array<uint8_t, 32>& h) {
    std::string s;
    for (uint8_t b : h) s += std::format("{:02x}", b);
    return s;
  };
  const uint8_t abc[] = {'a', 'b', 'c'};
  expect(hex(gdk::blake3({})) == "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262", "empty input");
  expect(hex(gdk::blake3(abc)) == "6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85", "\"abc\"");
}

// The f16 conversions of the semantics against the CPU's own F16C instructions (an independent,
// correctly rounded reference): f32 -> f16 to nearest even (v_cvt_f16_f32) and toward zero
// (v_cvt_pkrtz_f16_f32's low half) over every 7th f32 bit pattern, f16 -> f32 for all 65,536.
// NaN results are compared as "both NaN" (payload rules are not modelled from hardware).
void f16_tests() {
  std::printf("f16 conversions against F16C\n");
  using namespace gdk::lifter::gfx10;
  const Sem* rne = semantics_of("v_cvt_f16_f32");
  const Sem* rtz = semantics_of("v_cvt_pkrtz_f16_f32");
  uint64_t bad_rne = 0, bad_rtz = 0, bad_h2f = 0, checked = 0;
  uint32_t first_rne = 0, first_rtz = 0;
  auto is_nan16 = [](uint32_t h) { return (h & 0x7C00) == 0x7C00 && (h & 0x3FF) != 0; };
  for (uint64_t x = 0; x <= 0xFFFFFFFFull; x += 7) {
    const uint32_t v = uint32_t(x);
    bool scc = false;
    const __m128 in = _mm_castsi128_ps(_mm_cvtsi32_si128(int(v)));
    const uint32_t want_rne = uint32_t(_mm_cvtsi128_si32(_mm_cvtps_ph(in, _MM_FROUND_TO_NEAREST_INT))) & 0xFFFF;
    const uint32_t want_rtz = uint32_t(_mm_cvtsi128_si32(_mm_cvtps_ph(in, _MM_FROUND_TO_ZERO))) & 0xFFFF;
    const uint32_t got_rne = rne->eval(v, 0, 0, 0, scc) & 0xFFFF, got_rtz = rtz->eval(v, 0, 0, 0, scc) & 0xFFFF;
    if (!(got_rne == want_rne || (is_nan16(got_rne) && is_nan16(want_rne))) && bad_rne++ == 0) first_rne = v;
    if (!(got_rtz == want_rtz || (is_nan16(got_rtz) && is_nan16(want_rtz))) && bad_rtz++ == 0) first_rtz = v;
    ++checked;
  }
  for (uint32_t h = 0; h < 0x10000; ++h) {
    const float want = _mm_cvtss_f32(_mm_cvtph_ps(_mm_cvtsi32_si128(int(h))));
    const uint32_t wb = std::bit_cast<uint32_t>(want), gb = f16_to_f32_bits(h);
    if (!(wb == gb || (std::isnan(want) && std::isnan(std::bit_cast<float>(gb))))) ++bad_h2f;
  }
  expect(bad_rne == 0, std::format("v_cvt_f16_f32 matches F16C round-to-nearest on {} f32 patterns ({} differ{})", checked,
                                   bad_rne, bad_rne ? std::format(", first 0x{:08x}", first_rne) : ""));
  expect(bad_rtz == 0, std::format("v_cvt_pkrtz_f16_f32 matches F16C round-toward-zero ({} differ{})", bad_rtz,
                                   bad_rtz ? std::format(", first 0x{:08x}", first_rtz) : ""));
  expect(bad_h2f == 0, std::format("f16 -> f32 matches F16C for all 65536 halves ({} differ)", bad_h2f));
}

void gfx10_format_tests() {
  std::printf("GFX10 image-only formats\n");
  const uint32_t d = format_desc(134);
  expect(format_components(d) == 4 && format_width(d, 0) == 5 && format_width(d, 1) == 5 &&
             format_width(d, 2) == 5 && format_width(d, 3) == 1 && format_type(d) == NumType::unorm,
         "format 134 decodes as little-endian 5:5:5:1 UNORM channels");
  expect(format_desc(78) == 0 && format_desc(135) == 0,
         "unmodelled holes and format 135 remain unsupported");
  const std::string hlsl = format_hlsl();
  expect(hlsl.find("static const uint g_fmt[135]") != std::string::npos && hlsl.find("0x00451454u") != std::string::npos,
         "generated HLSL table includes format 134 and retains its packed descriptor");
}

// (2026-12-14) GDK_SEGMENT_EMIT=<captured .kind6 program>: emit it in Layout::segment_windows mode and write the
// HLSL beside it (<file>.segment.hlsl) for a dxc -spirv -D GDK_VULKAN compile check. Not a pass/fail test by itself.
// (2026-12-15) GDK_REFUSAL_REPORT=<dir>: every vs_*.bin / ps_*.bin there (GDK_ACO_DUMP) is translated for its stage;
// the refusal reasons are tallied (numbers and offsets folded) and the top ones printed with their counts.
void refusal_report() {
  const char* dir = std::getenv("GDK_REFUSAL_REPORT");
  if (!dir) return;
  std::map<std::string, uint32_t> reasons;
  std::map<std::string, std::string> examples;
  uint32_t total[3] = {}, ok[3] = {};
  std::map<std::string, uint32_t> inputs;
  uint32_t unidentified = 0;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    const std::string name = e.path().filename().string();
    const bool vs = name.starts_with("vs_"), ps = name.starts_with("ps_"), cs = name.starts_with("cs_");
    if (!vs && !ps && !cs) continue;
    std::FILE* f = _wfopen(e.path().c_str(), L"rb");
    if (!f) continue;
    std::vector<uint8_t> c;
    for (int ch; (ch = std::fgetc(f)) != EOF;) c.push_back(uint8_t(ch));
    std::fclose(f);
    if (c.size() < 40) continue;
    std::vector<uint32_t> code((c.size() - 36) / 4);
    std::memcpy(code.data(), c.data() + 36, code.size() * 4);
    auto prog = gdk::lifter::gfx10::build_program(code);
    gdk::lifter::gfx10::Layout lay;
    lay.stage = vs ? gdk::lifter::gfx10::Stage::vertex : gdk::lifter::gfx10::Stage::pixel;
    if (!vs && !cs) lay.pixel_interlock = true, lay.ps_input_ena = gdk::lifter::gfx10::position_inputs_from_code(prog);  // as the host supplies them
    if (!vs && !cs) {
      const uint32_t rd = gdk::lifter::gfx10::input_vgprs_read(prog) & 0x3Cu;
      ++inputs[lay.ps_input_ena ? std::format("0x{:x}", lay.ps_input_ena) : rd ? std::format("not identified, reads 0x{:x} (e.g. {})", rd, name) : "none read"];
      if (!lay.ps_input_ena && rd) ++unidentified;
      if (std::getenv("GDK_REFUSAL_INPUTS")) { std::printf("input 0x%x %s\n", lay.ps_input_ena, name.c_str()); continue; }  // names only, no translation
    }
    // (2026-12-22) GDK_REFUSAL_MESH=1: the cs_* files are mesh programs (Layout::mesh)
    const bool mesh = cs && std::getenv("GDK_REFUSAL_MESH");
    // (2026-12-16) GDK_REFUSAL_UINT_TARGETS=<mask>: pixel programs emitted for integer render targets (Layout::uint_targets)
    if (const char* ut = std::getenv("GDK_REFUSAL_UINT_TARGETS"); ut && !vs) lay.uint_targets = uint32_t(std::strtoul(ut, nullptr, 0));
    if (cs) {  // (2026-12-15) cs_<hash>_t<x>x<y>x<z>_w<32|64>.bin
      unsigned tx = 64, ty = 1, tz = 1, wv = 64;
      if (const size_t t = name.find("_t"); t != std::string::npos) std::sscanf(name.c_str() + t, "_t%ux%ux%u_w%u", &tx, &ty, &tz, &wv);
      lay.stage = gdk::lifter::gfx10::Stage::compute;
      lay.threads = std::max(1u, tx * ty * tz);
      lay.thread_shape = {tx, ty, tz};
      lay.wave64 = wv == 64;
      gdk::lifter::gfx10::pad_small_group(lay, tx, ty, tz, wv == 64);
      if (mesh) {  // every title mesh program: 128 x 1 x 1, wave64
        lay.mesh = true, lay.threads = 128, lay.thread_shape = {128, 1, 1}, lay.wave64 = true, lay.lds_bytes = 28672;
        lay.segment_windows = true, lay.max_images = gdk::lifter::gfx10::kMaxComputeImages, lay.hashed_tex_find = true, lay.step_limit = 512;
        lay.max_images = gdk::lifter::gfx10::kMaxImages, lay.sampled_images = 64, lay.sequential_blocks = true;
        lay.fast_fma = lay.fast_rcp = lay.fast_f16 = lay.fast_f16_rtz = lay.grouped_loads = true;
      }
    }
    // (2026-12-16) GDK_REFUSAL_FIND=<hex>: the runtime's refusal log names a pixel program by the FNV-1a 64 of its decoded
    // instruction words ([ps_<hex>]); prints the dump file holding it
    if (const char* fh = std::getenv("GDK_REFUSAL_FIND")) {
      uint64_t h = 1469598103934665603ull;
      for (const auto& in : prog.instructions)
        for (uint32_t k = 0; k < in.dwords; ++k)
          for (int b = 0; b < 4; ++b) h = (h ^ ((in.words[k] >> (8 * b)) & 0xFF)) * 1099511628211ull;
      if (h == std::strtoull(fh, nullptr, 16)) std::printf("found %s\n", name.c_str());
    }
    // (2026-12-16) GDK_REFUSAL_INPUTS=1: how many vertex programs read each set of input VGPRs (v0..v7) before writing them
    if (std::getenv("GDK_REFUSAL_INPUTS") && vs) {
      static std::map<uint32_t, int> hist;
      static bool hooked = false;
      ++hist[gdk::lifter::gfx10::input_vgprs_read(prog)];
      if (!hooked) hooked = true, std::atexit([] { for (auto& [m, n] : hist) std::printf("vs input VGPRs read 0x%02x: %d programs\n", m, n); });
    }
    // (2026-12-16) GDK_REFUSAL_DISASM=1: every program's whole disassembly (with "<-" on backward branches)
    if (std::getenv("GDK_REFUSAL_DISASM")) {
      std::printf("program %s\n", name.c_str());
      for (const auto& in : prog.instructions)
        std::printf("  %04x  %s%s\n", in.offset, in.disassemble().c_str(), in.is_branch && in.target <= in.offset ? "   <- loop" : "");
    }
    const auto r = gdk::lifter::gfx10::emit_hlsl(prog, lay);
    const int bucket = cs ? 2 : ps ? 1 : 0;
    ++total[bucket];
    if (r.error.empty()) {
      ++ok[bucket];
      // (2026-12-15) GDK_REFUSAL_EMIT_DIR: the HLSL of translated programs using the newer paths, for dxc checks
      if (const char* out = std::getenv("GDK_REFUSAL_EMIT_DIR")) {
        const char* tags[] = {"(uint64_t(", "dpp_x = quad_pick", "if (run) gdk_ucc", "SV_Target1", "f2h_rne(o[", "if (run) gdk_c", "Unclamped", "InterlockedMax", "float r = clamp(floor(f16tof32"};
        std::string tag;
        for (const char* t : tags)
          if (r.hlsl.find(t) != std::string::npos) tag += std::string(t).substr(0, 4);
        static int plain = 0;
        if (!tag.empty() || plain++ < 20) {
          std::FILE* o = std::fopen((std::string(out) + "/" + name + (vs ? ".vs" : ".ps") + ".hlsl").c_str(), "wb");
          if (o) std::fwrite(r.hlsl.data(), 1, r.hlsl.size(), o), std::fclose(o);
        }
      }
      continue;
    }
    std::string why = std::string(vs ? "vertex: " : cs ? "compute: " : "pixel: ") + r.error;
    std::string folded;
    for (size_t i = 0; i < why.size() && folded.size() < 260; ++i) {
      if (why[i] == '0' && i + 1 < why.size() && why[i + 1] == 'x') {
        folded += 'X', i += 2;
        while (i < why.size() && std::isxdigit(uint8_t(why[i]))) ++i;
        --i;
      } else if (std::isdigit(uint8_t(why[i]))) {
        folded += 'N';
        while (i + 1 < why.size() && std::isdigit(uint8_t(why[i + 1]))) ++i;
      } else folded += why[i];
    }
    ++reasons[folded];
    // (2026-12-15) GDK_REFUSAL_LISTING=<text>: the disassembly around the refused instruction of the first program whose
    // reason contains <text> (GDK_REFUSAL_LISTING_SKIP=n: the n+1-th such program)
    static int listing_skip = std::getenv("GDK_REFUSAL_LISTING_SKIP") ? std::atoi(std::getenv("GDK_REFUSAL_LISTING_SKIP")) : 0;
    if (const char* want = std::getenv("GDK_REFUSAL_LISTING"); want && r.error.find(want) != std::string::npos && listing_skip-- == 0) {
      const size_t x = std::getenv("GDK_REFUSAL_LISTING_LAST") ? r.error.rfind("0x") : r.error.find("0x");
      uint32_t off = x != std::string::npos ? uint32_t(std::strtoul(r.error.c_str() + x, nullptr, 16)) : ~0u;
      if (const char* la = std::getenv("GDK_REFUSAL_LISTING_AT")) off = uint32_t(std::strtoul(la, nullptr, 16));
      std::printf("listing %s: %s\n", name.c_str(), r.error.c_str());
      size_t at = 0;
      for (size_t k = 0; k < prog.instructions.size(); ++k)
        if (prog.instructions[k].offset == off) at = k;
      if (const char* tr = std::getenv("GDK_REFUSAL_TRACE_REG")) std::printf("%s", gdk::lifter::gfx10::taint_trace(prog, uint32_t(std::atoi(tr))).c_str());
      for (size_t k = at > 12 ? at - 12 : 0; k < prog.instructions.size() && k < at + 40; ++k)
        std::printf("  %s%04x  %s\n", k == at ? ">" : " ", prog.instructions[k].offset, prog.instructions[k].disassemble().c_str());
    }
    if (!examples.contains(folded)) {  // one example instruction (the offset in the reason) per reason
      const size_t x = r.error.find("0x");
      const uint32_t off = x != std::string::npos ? uint32_t(std::strtoul(r.error.c_str() + x, nullptr, 16)) : ~0u;
      for (const auto& in : prog.instructions)
        if (in.offset == off) examples[folded] = in.disassemble();
    }
  }
  std::printf("pixel inputs: %u programs read registers that are not identified\n", unidentified);
  for (const auto& [k, n] : inputs)
    if (k.starts_with("0x") || k == "none read") std::printf("  %5u  %s\n", n, k.c_str());
  uint32_t shown = 0;
  for (const auto& [k, n] : inputs)
    if (k.starts_with("not") && shown++ < 14) std::printf("  %5u  %s\n", n, k.c_str());
  std::printf("refusal report: vertex %u of %u translated, pixel %u of %u translated, compute %u of %u translated\n", ok[0], total[0], ok[1],
              total[1], ok[2], total[2]);
  std::vector<std::pair<uint32_t, std::string>> top;
  const char* only = std::getenv("GDK_REFUSAL_STAGE");  // (2026-12-15) "vertex" / "pixel" / "compute": that stage's reasons only
  for (const auto& [k, v] : reasons)
    if (!only || k.starts_with(std::string(only) + ":")) top.push_back({v, k});
  std::sort(top.rbegin(), top.rend());
  for (size_t i = 0; i < top.size() && i < 25; ++i)
    std::printf("  %5u  %s\n         e.g. %s\n", top[i].first, top[i].second.c_str(), examples[top[i].second].c_str());
}
void segment_emit_check() {
  const char* path = std::getenv("GDK_SEGMENT_EMIT");
  if (!path) return;
  std::FILE* f = std::fopen(path, "rb");
  if (!f) return;
  std::vector<uint8_t> c;
  for (int ch; (ch = std::fgetc(f)) != EOF;) c.push_back(uint8_t(ch));
  std::fclose(f);
  if (c.size() < 40) return;
  std::vector<uint32_t> code((c.size() - 36) / 4);
  std::memcpy(code.data(), c.data() + 36, code.size() * 4);
  auto prog = gdk::lifter::gfx10::build_program(code);
  gdk::lifter::gfx10::Layout lay;
  lay.wave64 = true, lay.threads = 64, lay.segment_windows = std::getenv("GDK_SEGMENT_EMIT_FLAT") == nullptr;
  lay.native_wave32 = std::getenv("GDK_SEGMENT_EMIT_NATIVE") != nullptr;  // (2026-12-15) native subgroup ops
  if (const char* st = std::getenv("GDK_SEGMENT_EMIT_STAGE"))  // (2026-12-15) vertex / pixel programs (offline shader bench)
    lay.stage = std::string_view(st) == "pixel" ? gdk::lifter::gfx10::Stage::pixel : gdk::lifter::gfx10::Stage::vertex, lay.segment_windows = false;
  if (const char* t = std::getenv("GDK_SEGMENT_EMIT_THREADS")) lay.threads = uint32_t(std::atoi(t)), lay.thread_shape = {lay.threads, 1, 1};
  const auto e = gdk::lifter::gfx10::emit_hlsl(prog, lay);
  std::printf("segment emit: %zu instructions, %s, %zu bytes of HLSL\n", prog.instructions.size(), e.error.empty() ? "emitted" : e.error.c_str(),
              e.hlsl.size());
  if (std::FILE* o = std::fopen((std::string(path) + ".segment.hlsl").c_str(), "wb")) std::fwrite(e.hlsl.data(), 1, e.hlsl.size(), o), std::fclose(o);
}
// (2026-12-23) pos1 of a vertex program: clip distances when its x component is exported, refused when it can only be the layer or viewport index
void clip_export_tests() {
  namespace lg = gdk::lifter::gfx10;
  for (const auto& [en, clip] : {std::pair{1u, true}, {0xFu, true}, {4u, false}}) {  // exp pos0 v0..v3; exp pos1 v6.. done; s_endpgm
    const std::vector<uint32_t> code = {0xF80000CFu, 0x03020100u, 0xF80008D0u | en, 0x06060606u, 0xBF810000u};
    lg::Layout lay;
    lay.stage = lg::Stage::vertex;
    const auto e = lg::emit_hlsl(lg::build_program(code), lay);
    const bool has = e.hlsl.find("float4 clip0 : SV_ClipDistance0") != std::string::npos && e.hlsl.find("gdk_out.clip0 = o_clip0") != std::string::npos;
    expect(clip ? e.error.empty() && has : !e.error.empty(), std::format("vertex pos1 export, components 0x{:x}: {}", en, clip ? "a clip distance" : "refused"));
  }
}
// (2026-12-22) scalar_descriptors: a T# whose heap index comes from a constant buffer is found; one with a lane-dependent index is not.
void scalar_descriptor_tests() {
  namespace lg = gdk::lifter::gfx10;
  std::map<uint64_t, uint32_t> mem{{0x20020, 0x30000}, {0x20024, 0}, {0x20028, 64}, {0x2002C, 0}, {0x30008, 3}};
  for (uint32_t k = 0; k < 8; ++k) mem[0x40060 + 4 * k] = 0xA0 + k;
  const auto read = [&](uint64_t a, uint32_t* w, uint32_t n) {
    for (uint32_t k = 0; k < n; ++k) {
      const auto it = mem.find(a + 4 * k);
      if (it == mem.end()) return false;
      w[k] = it->second;
    }
    return true;
  };
  const uint32_t user[] = {0x20000, 0x1234, 0x40000};  // s8 a table, s9 a constant, s10 the heap
  std::vector<uint32_t> w = {0xBE890380, 0xBE8B0380,  // s_mov_b32 s9, 0; s_mov_b32 s11, 0
                             0xF4080004, 0xFA000020,  // s_load_dwordx4 s[0:3], s[8:9], 0x20
                             0xF4200100, 0xFA000008,  // s_buffer_load_dword s4, s[0:3], 8
                             0x8F048504,              // s_lshl_b32 s4, s4, 5
                             0xF40C0405, 0x08000000,  // s_load_dwordx8 s[16:23], s[10:11], s4
                             0xBF810000};
  std::vector<lg::ScalarDescriptor> out;
  lg::scalar_descriptors(*lg::scalar_plan(lg::build_program(w)), 8, user, read, out);
  expect(out.size() == 2 && out[0].address == 0x20020 && out[0].dwords == 4 && out[1].address == 0x40060 && out[1].dwords == 8 && out[1].words[7] == 0xA7,
         std::format("scalar descriptors: the buffer-indexed T# is found ({} descriptors)", out.size()));
  w[6] = 0x7E080500;  // v_readfirstlane_b32 s4, v0
  out.clear();
  lg::scalar_descriptors(*lg::scalar_plan(lg::build_program(w)), 8, user, read, out);
  expect(out.size() == 1, std::format("scalar descriptors: a lane-dependent index gives none ({} descriptors)", out.size()));
  // (2026-12-24) the planner of the fast form: a buffer whose place in the table a compare chooses
  for (const uint32_t compare : {0xBF06830Au, 0xB48A0003u, 0xBF068383u, 0xBF078383u})  // s10 == 3 by either kind; 3 == 3; 3 != 3 (settled while planning)
    for (const uint32_t value : {3u, 4u}) {
      std::vector<uint32_t> p = {compare, 0x850C80A0,        // s_cselect_b32 s12, 32, 0
                                 0xF4080004, 0x18000000,     // s_load_dwordx4 s[0:3], s[8:9], s12
                                 0xF4200100, 0xFA000000,     // s_buffer_load_dword s4, s[0:3], 0
                                 0x7E020204,                 // v_mov_b32 v1, s4
                                 0xBF810000};
      std::array<uint32_t, 11> with{};
      with[8] = 0x20000, with[10] = value;
      const auto plan = lg::descriptor_plan(lg::build_program(p), 11, false);
      lg::DescriptorValues val;
      if (plan) lg::evaluate_descriptors(*plan, with, [](uint64_t a, uint32_t* w, uint32_t n) { for (uint32_t k = 0; k < n; ++k) w[k] = uint32_t(a) + 4 * k; return true; }, val);
      const bool yes = compare == 0xBF068383u || (compare != 0xBF078383u && value == 3);
      uint32_t got = 0;  // (the table itself is a buffer of the plan, too: a pointer)
      for (size_t k = 0; plan && k < plan->buffers.size() && k < val.buffers.size(); ++k) if (!plan->buffers[k].pointer) got = val.buffers[k][0];
      expect(got == (yes ? 0x20020u : 0x20000u), std::format("descriptor plan: chosen by compare {:08x} of {}: 0x{:x} (should be 0x{:x})", compare, value, got, yes ? 0x20020 : 0x20000));
    }
  // (2026-12-26) the table's address changes places with something only the program knows, by three XORs, and is read from its new place: the title's largest lighting programs do so
  const auto names = [](uint64_t a, uint32_t* p, uint32_t n) { for (uint32_t k = 0; k < n; ++k) p[k] = uint32_t(a) + 4 * k; return true; };
  for (const uint32_t wide : {1u, 2u})
    for (uint32_t order = 0; order < 8; ++order)            // which operand of each XOR stands first
      for (const int spoiled : {0, 1, 2, 3}) {              // 1..3: that XOR takes another register: no exchange, and nothing may be claimed
        const uint32_t op = wide == 2 ? 0x89800000u : 0x89000000u;
        const auto x = [&](int which, uint32_t d) {
          uint32_t a = 8, b = 4;
          if ((order >> (which - 1)) & 1) std::swap(a, b);
          if (spoiled == which) (d == a ? b : a) = 14;
          return op | d << 16 | b << 8 | a;
        };
        std::vector<uint32_t> p = {0x7E080500, wide == 2 ? 0x7E0A0500u : 0xBE850380u,  // v_readfirstlane_b32 s4, v0 (and s5, or s5 = 0)
                                   x(1, 8), x(2, 4), x(3, 8),
                                   0xF4080002, 0xFA000020,   // s_load_dwordx4 s[0:3], s[4:5], 0x20
                                   0xF4200300, 0xFA000000,   // s_buffer_load_dword s12, s[0:3], 0
                                   0x7E02020C,               // v_mov_b32 v1, s12
                                   0xBF810000};
        std::array<uint32_t, 11> with{};
        with[8] = 0x20000;
        const auto plan = lg::descriptor_plan(lg::build_program(p), 11, false, -1, true);
        lg::DescriptorValues val;
        if (plan) lg::evaluate_descriptors(*plan, with, names, val);
        uint32_t got = 0;
        for (size_t k = 0; plan && k < plan->buffers.size() && k < val.buffers.size(); ++k) if (!plan->buffers[k].pointer && !plan->buffers[k].found) got = val.buffers[k][0];
        // (the third XOR only gives the other register its new value: the table's address is in place before it)
        const uint32_t want = spoiled == 0 ? 0x20020u : 0u;
        expect(got == want, std::format("descriptor plan: {} registers change places by XOR, order {}, spoiled {}: 0x{:x} (should be 0x{:x})", wide, order, spoiled, got, want));
      }
  // ... and with other instructions between the three (psos 52753, 52708, 52696): moves of other registers do no harm; one that writes either of the two, or too many of them, and nothing is claimed
  for (const int between : {0, 1, 2, 3, 4, 5}) {
    std::vector<uint32_t> p = {0x7E080500, 0x7E0A0500, 0x89880408};                                          // s_xor_b64 s[8:9], s[8:9], s[4:5]
    if (between == 1) p.insert(p.end(), {0xBE940315, 0xBE950316, 0x7E060280});                               // s_mov_b32 s20, s21; s21, s22; v_mov_b32 v3, 0
    if (between == 2) p.push_back(0xBE890380);                                                               // s_mov_b32 s9, 0
    if (between == 3) p.push_back(0xBE840380);                                                               // s_mov_b32 s4, 0
    if (between == 4) p.insert(p.end(), 20, 0xBE940315);
    p.push_back(0x89840408);                                                                                 // s_xor_b64 s[4:5], s[8:9], s[4:5]
    if (between == 5) p.push_back(0xBE960314);                                                               // s_mov_b32 s22, s20
    p.insert(p.end(), {0x89880408, 0xF4080002, 0xFA000020, 0xF4200300, 0xFA000000, 0x7E02020C, 0xBF810000});  // the third, and the reads as above
    std::array<uint32_t, 11> with{};
    with[8] = 0x20000;
    const auto plan = lg::descriptor_plan(lg::build_program(p), 11, false, -1, true);
    lg::DescriptorValues val;
    if (plan) lg::evaluate_descriptors(*plan, with, names, val);
    uint32_t got = 0;
    for (size_t k = 0; plan && k < plan->buffers.size() && k < val.buffers.size(); ++k) if (!plan->buffers[k].pointer && !plan->buffers[k].found) got = val.buffers[k][0];
    const uint32_t want = between >= 2 && between <= 4 ? 0u : 0x20020u;
    expect(got == want, std::format("descriptor plan: registers change places with other instructions between, case {}: 0x{:x} (should be 0x{:x})", between, got, want));
  }
  // (2026-12-24) a branch on a compare: the first load is skipped when s10 is 3 (whatever SCC was before), by either kind of compare; an unknown register skips nothing
  const auto any = [](uint64_t a, uint32_t* p, uint32_t n) { for (uint32_t k = 0; k < n; ++k) p[k] = uint32_t(a) + 4 * k; return true; };
  for (const uint32_t compare : {0xBF06830Au, 0xB48A0003u})      // s_cmp_eq_u32 s10, 3; s_cmpk_eq_u32 s10, 3
    for (const uint32_t before : {0xBF068080u, 0xBF078080u})     // s_cmp_eq_u32 0, 0 (true); s_cmp_lg_u32 0, 0 (false)
      for (const uint32_t value : {3u, 4u, 0u}) {
        std::vector<uint32_t> p = {before, compare, 0xBF850002,  // s_cbranch_scc1 over the next load
                                   0xF40C0404, 0xFA000000,       // s_load_dwordx8 s[16:23], s[8:9], 0
                                   0xF40C0604, 0xFA000040,       // s_load_dwordx8 s[24:31], s[8:9], 0x40
                                   0xBF810000};
        const uint32_t with[] = {0x20000, 0, value};
        const auto program = lg::build_program(p);
        for (const auto keep : {lg::ScalarKeep::whole, lg::ScalarKeep::descriptors, lg::ScalarKeep::textures}) {
          out.clear();
          lg::scalar_descriptors(*lg::scalar_plan(program, keep), 8, std::span(with).first(value ? 3 : 2), any, out);
          const size_t want = value == 3 ? 1 : 2;
          expect(out.size() == want && out.back().address == 0x20040, std::format("scalar descriptors: compare {:08x} of {} behind {:08x}, plan {}: {} loads (should be {})", compare,
                                                                                value, before, int(keep), out.size(), want));
        }
      }
}

int main() {
  refusal_report();
  segment_emit_check();
  inflate_tests();
  blake3_tests();
  f16_tests();
  clip_export_tests();
  gfx10_format_tests();
  std::printf("decoder\n");
  one({0xBE800301}, "s_mov_b32", 1, "s_mov_b32 s0, s1");
  one({0xBE8203FF, 0x12345678}, "s_mov_b32", 2, "s_mov_b32 s2, 0x12345678");
  one({0x7E000301}, "v_mov_b32", 1, "v_mov_b32 v0, v1");
  one({0x060002F2}, "v_add_f32", 1, "v_add_f32 v0, 1, v1");
  one({0xD54B0000, 0x040E0501}, "v_fma_f32", 2, "v_fma_f32 v0, v1, v2, v3");
  one({0xF4080100, 0xFA000010}, "s_load_dwordx4", 2, "s_load_dwordx4 s4, s[0:1], 0x10");
  one({0xBF8C0000}, "s_waitcnt", 1);
  one({0xDC308FF0, 0x02140001}, "global_load_dword", 2, "global_load_dword v2, v1, s[20:21], offset:-16");
  one({0xDC3C8008, 0x067D0004}, "global_load_dwordx3", 2, "global_load_dwordx3 v6, v[4:5], off, offset:8");
  one({0xBF810000}, "s_endpgm", 1, "s_endpgm");
  // DPP16 on a VOP1: one control dword follows.
  one({0x7E0002FA, 0x000000E4}, "v_mov_b32", 2);

  std::printf("control flow\n");
  // 0x0: s_cbranch_scc0 +1  -> 0x8
  // 0x4: s_nop 0
  // 0x8: s_endpgm
  // 0xc: garbage after the end, never decoded
  const std::vector<uint32_t> prog = {0xBF840001, 0xBF800000, 0xBF810000, 0xFFFFFFFF};
  auto p = build_program(prog);
  expect(p.ok(), std::format("program decodes cleanly ({} problem(s))", p.problems.size()));
  expect(p.instructions.size() == 3, std::format("3 instructions decoded (got {}), trailing data untouched", p.instructions.size()));
  expect(p.blocks.size() == 3, std::format("3 blocks (got {})", p.blocks.size()));
  if (p.blocks.size() == 3) {
    expect(p.blocks[0].successors.size() == 2, "branch block has a taken and a fall-through successor");
    expect(p.blocks[1].successors.size() == 1 && p.blocks[1].successors[0] == 2, "s_nop falls through to the end");
    expect(p.blocks[2].ends_program, "last block ends the program");
  }
  // A branch out of the code is reported, not followed.
  auto bad = build_program(std::vector<uint32_t>{0xBF820010, 0xBF810000});
  expect(!bad.ok() && !bad.problems.empty(), "branch outside the code is a problem: " + (bad.problems.empty() ? std::string() : bad.problems[0]));

  std::printf("console container\n");
  // DXBC container: header (32 bytes) + one part offset, then 'ACCC' | size | 256-byte header
  // [+ tag] | code, in the layout measured on the title's FidelityFX containers.
  // The measured layout: 256-byte header, 36-byte block, code at +292. `nop`: the code starts
  // with a VOP3 v_nop whose ignored source fields are all 255 (the literal selector): a
  // decoder that honoured them would swallow the next instruction.
  auto container = [&](bool nop) {
    std::vector<uint32_t> code = {0xBF840001, 0xBF800000, 0xBF810000};
    if (nop) code.insert(code.begin(), {0xD5801234, 0xFFFFFFFF});
    std::vector<uint8_t> part(292 + code.size() * 4, 0);
    const uint32_t size = static_cast<uint32_t>(part.size());
    std::memcpy(part.data() + 12, &size, 4);
    const uint32_t block_tag = 0xD5800042;
    std::memcpy(part.data() + 256, &block_tag, 4);
    std::memcpy(part.data() + 292, code.data(), code.size() * 4);
    std::vector<uint8_t> c(36 + 8 + part.size(), 0);
    std::memcpy(c.data(), "DXBC", 4);
    const uint32_t total = static_cast<uint32_t>(c.size()), one = 1, off = 36;
    std::memcpy(c.data() + 24, &total, 4);
    std::memcpy(c.data() + 28, &one, 4);
    std::memcpy(c.data() + 32, &off, 4);
    std::memcpy(c.data() + 36, "ACCC", 4);
    std::memcpy(c.data() + 40, &size, 4);
    std::memcpy(c.data() + 44, part.data(), part.size());
    return c;
  };
  for (bool nop : {false, true}) {
    auto c = container(nop);
    auto info = gdk::lifter::inspect_container(c);
    const size_t want = nop ? 4 : 3;
    expect(info.kind == gdk::lifter::ConsoleProgramInfo::Kind::accc && info.code_offset == 292 && info.program.ok() &&
               info.program.instructions.size() == want,
           std::format("ACCC part {} leading v_nop: code at +{}, {} instructions{}", nop ? "with" : "without",
                       info.code_offset, info.program.instructions.size(),
                       nop && !info.program.instructions.empty()
                           ? " (first: " + info.program.instructions[0].mnemonic() + ", " +
                                 std::to_string(info.program.instructions[0].dwords) + " dwords)"
                           : ""));
    gdk::lifter::ConsoleShaderLifter lifter;
    auto r = lifter.lift({gdk::gfx::ConsoleStage::compute, c, false, nullptr});
    expect(!r.ok() && r.error.find(std::format("decoded ({} instructions", want)) != std::string::npos,
           "lifter reports where it stops: " + r.error);
  }

  scalar_descriptor_tests();
  std::printf("\nlifter_selftest: %d failure(s)\n", g_failures);
  return g_failures;
}
