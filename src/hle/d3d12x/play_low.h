#pragma once
// (2026-12-27) The low graphics setting: three parts of the play mode that leave work of the picture out, where play_mode.h only hands the title's programs smaller numbers. GDK_PLAY_MODE=1 turns all of them on,
// each has its own name too (0: off in the play mode; 1: on without it). Off by themselves, and then nothing here runs. None of it is the title's own picture, and the log says so every 10 s.
//
// GDK_PLAY_720: the picture is 1280x720 up to the window. The title draws 1280x720 inside and enlarges to 1920x1080, because it believes in such a television; saying otherwise changes nothing (GDK_TV_720, exec369). So this
//   layer does not enlarge: its own step behind the picture (light_upscaler.h) gathers the samples of the pictures before at 1280x720, and the title's draw that sets exposure, colours and grain goes into a host image of
//   1280x720 for its surface of 1920x1080. The title does not know. That draw and the three programs that read its surface take their places as parts of the whole picture and sample with a filter (read out of their
//   programs); the last of them, the copy into the surface that is shown, enlarges by doing so. The interface has a surface of 1920x1080 of its own and stays as sharp as it was. In between the title reads its enlarged
//   surface texel by texel (exposure, skin and hair), so that surface keeps its size and is filled by a filter in five reads (kEnlarge).
// GDK_PLAY_NO_LENS: no motion blur: the program that looks for the fastest motion of each tile (52537) and the two draws that spread it and blur (56324, 56325) are left out. The colour step lays their surface, premultiplied,
//   over the picture; nobody writes it any more, so it reads zero: nothing is laid over. Bloom, flares, exposure and grain stay: the first ones make the brightness, grain is a line of the colour step.
// GDK_PLAY_LAMPS: the lamps' shadow masks (28de0e3dd71faaff, c6dd5bbd2b2ed5a0) by a shorter text (shorten_lamps). Every lamp has the title's own filter for lamps of little weight, two comparisons in place of six and, where
//   the edge is wide, eight more reads; no march of twelve reads before the surface (contact shadows); no second, closer map for the two lamps that have one. The map with the scenery and the people in it is read as ever, so
//   no lamp shines through a wall. Lab, a recorded street of the film: 27 -> 5.4 ms and 2.9 -> 1.3 beside a busy processor; one mask in a thousand texels lit where it was dark, one to two in a hundred dark where it was lit.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>

namespace gdk::hle::d3d12x::play_low {
enum Part : uint32_t { k720, kNoLens, kLamps, kParts };
inline constexpr const char* kSwitch[kParts] = {"GDK_PLAY_720", "GDK_PLAY_NO_LENS", "GDK_PLAY_LAMPS"};
// `value(name)`: what the environment says, null: nothing. Its own name decides, else GDK_PLAY_MODE.
template <class Value>
bool part_on(const Value& value, Part part) {
  const char* v = value(kSwitch[part]);
  if (!v || !*v) v = value("GDK_PLAY_MODE");
  return v && *v && *v != '0';
}
inline bool on(Part part) {
  static const uint32_t is = [] {
    uint32_t m = 0;
    for (uint32_t k = 0; k < kParts; ++k) if (part_on([](const char* n) -> const char* { return std::getenv(n); }, Part(k))) m |= 1u << k;
    return m;
  }();
  return is >> part & 1;
}
struct Every {  // true once in 10 s, and then the seconds since the last time
  uint64_t since = 0;
  double seconds = 0;
  bool due() {
    const uint64_t now = GetTickCount64();
    if (!since) since = now;
    if (now - since < 10000) return false;
    seconds = double(now - since) / 1000, since = now;
    return true;
  }
};

// ---- GDK_PLAY_720 ----
inline constexpr uint32_t kWide = 1280, kHigh = 720;
inline constexpr uint32_t kEnlargeTag = 4000000004u;  // stands where a pipeline's number does, for its times
// The surface of the title's last colour step, by size and format (VK_FORMAT_A2B10G10R10_UNORM_PACK32), with one level.
inline constexpr bool tone_surface(uint32_t wide, uint32_t high, uint32_t format, uint32_t levels) { return wide == 1920 && high == 1080 && format == 64 && levels <= 1; }
// ... behind which stands the smaller image. Its readers sample it as a part of the whole, so no place in it is to be reckoned anew for them.
inline constexpr bool tone_image(uint32_t has_wide, uint32_t has_high, uint32_t format, uint32_t wide, uint32_t high) {
  return ((has_wide == kWide && has_high == kHigh) || (has_wide == 1600 && has_high == 900)) && tone_surface(wide, high, format, 1);  // (1600x900: GDK_PLAY_LINES=900, play_sharp.h)
}
struct ToneTally {  // draws into it, their ms by the program's own measurement, and what they would have cost at 1920x1080
  std::atomic<uint32_t> draws{0};
  std::atomic<float> ms{0};
  void drew(float each_million, uint32_t pixels = kWide * kHigh) { ++draws, ms.store(ms.load() + each_million * float(pixels) / 1e6f); }  // (one thread replays)
};
inline ToneTally g_tone;

struct EnlargePush { float out_inv[2], in_size[2]; uint32_t out_size[2]; };
static_assert(sizeof(EnlargePush) == 24);
// Bindings: 0 the small picture as light_upscaler.h keeps it (luma and two differences, by the logarithm), 1 the result, 2 a linear, clamping sampler.
inline constexpr char kEnlarge[] = R"(
struct Push { float2 out_inv, in_size; uint2 out_size; };
[[vk::push_constant]] Push P;
[[vk::binding(0, 0)]] Texture2D<float4> small;
[[vk::binding(1, 0)]] [[vk::image_format("unknown")]] RWTexture2D<float4> result;
[[vk::binding(2, 0)]] SamplerState smooth;
float3 take_out(float3 c) {
  const float s = 17.0 * max(c.r, max(c.g, c.b));
  return s < 1.0 ? c * 17.0 : c * (17.0 * (asfloat(0x3F800000u + uint(min(s, 16.0) * 8388608.0)) - 1.0) / s);
}
float3 to_rgb(float3 c) { const float t = c.x - c.z; return float3(t + c.y, c.x + c.z, t - c.y); }
float3 at(float x, float y) { return small.SampleLevel(smooth, float2(x, y), 0).rgb; }
[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
  if (any(id >= P.out_size)) return;
  // a bicubic filter in five bilinear reads (its corners weigh next to nothing)
  const float2 p = (float2(id) + 0.5) * P.out_inv * P.in_size, c = floor(p - 0.5) + 0.5, f = p - c;
  const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
  const float2 m = w1 + w2, a = (c - 1.0) / P.in_size, b = (c + w2 / m) / P.in_size, d = (c + 2.0) / P.in_size;
  const float k[5] = {m.x * w0.y, w0.x * m.y, m.x * m.y, w3.x * m.y, m.x * w3.y};
  const float3 h = (at(b.x, a.y) * k[0] + at(a.x, b.y) * k[1] + at(b.x, b.y) * k[2] + at(d.x, b.y) * k[3] + at(b.x, d.y) * k[4]) / (k[0] + k[1] + k[2] + k[3] + k[4]);
  result[id] = float4(min(take_out(saturate(to_rgb(h))), 65504.0), 1.0);
}
)";
// The step behind the picture without its result: only what it keeps for the next picture, which is what kEnlarge reads. Empty: another text than expected.
inline std::string gather_only(std::string_view hlsl) {
  std::string s(hlsl);
  for (const std::string_view gone : {std::string_view("[[vk::binding(5, 0)]] [[vk::image_format(\"unknown\")]] RWTexture2D<float4> result;\n"), std::string_view("  result[id] = float4(light, 1.0);\n")}) {
    const size_t at = s.find(gone);
    if (at == s.npos || s.find(gone, at + 1) != s.npos) return {};
    s.erase(at, gone.size());
  }
  return s;
}

// ---- GDK_PLAY_NO_LENS ---- by the first 16 digits of lean_code_key; the surfaces they are for, so that few are looked at
inline bool lens_program(std::string_view key) { return key.starts_with("50b2f2b949a37f32"); }                                             // 960x540 -> 120x68: the fastest motion of a tile
inline bool lens_draw(std::string_view key) { return key.starts_with("12726a801c8090a4") || key.starts_with("7602ddd2990954bc"); }          // its neighbours' too; the blur itself
inline constexpr bool lens_target(uint32_t wide, uint32_t high) { return (wide == 960 && high == 540) || (wide == 120 && high == 68); }
struct LensTally { std::atomic<uint32_t> programs{0}, draws{0}; };
inline LensTally g_lens;

// ---- GDK_PLAY_LAMPS ----
struct Shorter { uint32_t filters = 0, marches = 0, closer = 0, widths = 0; bool done = false; };
// Three questions of the translated text get their answer beforehand, and the compiler drops the other way: bit 5 of a map's flags, "two comparisons are enough" (asked for the closer map and for the whole one); bit 16 of a
// lamp's, "it has contact shadows"; and whether this lamp is one of the two with a closer map. And the two comparisons take places 0.35 of the lamp's own width apart (+112 of a map's record): the width they read (+96) is
// that of lamps made for them, and with it edges of the others lay somewhere else. Not found as often as they should be: the text stays as it is.
inline Shorter shorten_lamps(std::string& hlsl) {
  Shorter r;
  using Fits = bool (*)(std::string_view before, std::string_view behind);
  // `what` begins behind "<n>" of a line "<head>s<n>"; `fits`: the text up to that line, and from the next line on
  const auto answer = [](const std::string& in, std::string_view head, std::string_view what, Fits fits, std::string_view says, std::string& out) {
    uint32_t n = 0;
    size_t from = 0;
    for (size_t at = in.find(what); at != in.npos; at = in.find(what, at + 1)) {
      const size_t line = in.rfind('\n', at) + 1, end = at + what.size();
      if (in.compare(line, head.size(), head) || in.find_first_not_of("0123456789", line + head.size()) != at) continue;
      if (!fits(std::string_view(in).substr(0, line), std::string_view(in).substr(end, 96))) continue;
      out.append(in, from, end - from), out += says, from = end, ++n;
    }
    out.append(in, from, in.npos);
    return n;
  };
  constexpr Fits kept = [](std::string_view, std::string_view behind) { return behind.starts_with("s") && behind.substr(0, behind.find('\n')).ends_with(" = (scc ? 1u : 0u);"); };
  constexpr Fits asked = [](std::string_view, std::string_view behind) { return behind.starts_with("if (!scc) {\n"); };
  std::string a, b, c;
  r.filters = answer(hlsl, "scc = ((s", " >> (0x5u & 31u)) & 1u) != 0u;\n", kept, "scc = true;\n", a);
  r.marches = answer(a, "scc = ((s", " >> (0x10u & 31u)) & 1u) != 0u;\n", asked, "scc = false;\n", b);
  // "scc = s<a> == s<b>;", "s<c> = (scc ? 1u : 0u);", "{ uint r = (scc ? 1u : 0u) | s<d>; scc = r != 0; s<d> = r; }", "s<e> = (scc ? 1u : 0u);": it is the first or the second of the two
  constexpr std::string_view either = "{ uint r = (scc ? 1u : 0u) | s";
  size_t from = 0;
  for (size_t at = b.find(either); at != b.npos; at = b.find(either, at + 1)) {
    const size_t end = b.find('\n', at) + 1, before = at > 1 ? b.rfind('\n', at - 2) : b.npos, first = before == b.npos || !before ? b.npos : b.rfind('\n', before - 1);
    if (!end || first == b.npos || b[at - 1] != '\n') continue;
    const std::string_view text(b), second = text.substr(before + 1, at - before - 2), one = text.substr(first + 1, before - first - 1);
    if (!kept({}, text.substr(end, 96)) || !second.ends_with(" = (scc ? 1u : 0u);") || !one.starts_with("scc = s") || one.find(" == s") == one.npos) continue;
    c.append(b, from, end - from), c += "scc = false;\n", from = end, ++r.closer;
  }
  c.append(b, from, b.npos);
  // "{ uint q0 = buf<n>.Load(s<m> + 96u); s<k> = q0; }" with the same at 112 behind it
  constexpr std::string_view load = "{ uint q0 = buf", tail = " + 96u); s";
  for (size_t at = c.find(tail); at != c.npos; at = c.find(tail, at + 1)) {
    const size_t line = c.rfind('\n', at) + 1, end = c.find('\n', at) + 1;
    if (c.compare(line, load.size(), load) || !end) continue;
    const std::string read = c.substr(line + 12, at - line - 12);  // "buf<n>.Load(s<m>"
    if (const std::string beside = "{ uint q0 = " + read + " + 112u); s"; c.compare(end, beside.size(), beside)) continue;
    const std::string now = "asuint(0.35 * abs(asfloat(" + read + " + 112u))))";
    c.replace(line + 12, read.size() + 7, now), ++r.widths;
  }
  r.done = r.filters == 2 && r.marches == 1 && r.closer == 1 && r.widths == 2;
  if (r.done) hlsl = std::move(c);
  return r;
}
// (2026-12-28) The two comparisons of the short text lie on a ring around the place, 0.35 of the lamp's width away (0.56 for the faces of a cube). Behind something narrower than that, a pole or an arm, both see past it
// at some of the angles: lit texels in the middle of the shadow, a grain that the step behind the picture did not get smooth (the wall behind the television). Two more between them, at 0.2 and 0.8 of the way from the one to the
// other, where they count 0.4 each and the outer ones 0.1. Lab, the recorded street: 5.4 -> 6.05 ms; at soft edges 12.5 of 255 from the title's own mask in place of 21.0, dark where the title's is lit 0.19 % in place of 1.89.
// Works on the text behind straighten_reads(), on the short way of its reads, and finds the pairs by the width they use. c6dd5bbd2b2ed5a0 has none: it stays. GDK_PLAY_LAMP_EDGES=0: two, as before.
inline bool soft_edges() {
  static const bool v = [] { const char* e = std::getenv("GDK_PLAY_LAMP_EDGES"); return !(e && *e == '0'); }();
  return v;
}
struct Softer { uint32_t widths = 0, spots = 0, cubes = 0; bool done = false; };
inline Softer soften_lamps(std::string& hlsl) {
  Softer r;
  constexpr std::string_view wide = "{ uint q0 = asuint(0.35 * abs(asfloat(", read = "{ const uint4 e = w", compare = "[e.y & 255u].SampleCmpLevelZero(qc1, ", start = "\n[numthreads(";
  enum : uint32_t { kNone, kSpot, kCube } pair = kNone;
  uint32_t twice = 0;
  std::string out, width, first;  // the width's name; the first comparison's result
  out.reserve(hlsl.size() + 4096);
  for (size_t at = 0, end; at < hlsl.size(); at = end) {
    end = hlsl.find('\n', at);
    end = end == hlsl.npos ? hlsl.size() : end + 1;
    const std::string_view line = std::string_view(hlsl).substr(at, end - at);
    if (line.starts_with(wide) && line.ends_with(" = q0; }\n")) {
      const size_t from = line.rfind("; s", line.size() - 10) + 2;
      width = line.substr(from, line.size() - 9 - from), pair = kNone, twice = 0, ++r.widths;
    } else if (!width.empty() && line[0] == 'v') {
      if (line.ends_with(" = asuint(asfloat(0x3FCCCCCDu) * abs(asfloat(" + width + ")));\n")) pair = kCube, first.clear();
      const size_t n = line.find(" = asuint(asfloat(" + width + ") * asfloat(");
      twice = n != line.npos && line.ends_with("* asfloat(" + std::string(line.substr(0, n)) + "));\n") ? twice + 1 : 0;  // "v47 = width * v47", and the same for the other of sine and cosine
      if (twice == 2) pair = kSpot, first.clear();
    }
    const size_t c = pair && line.starts_with(read) ? line.find(compare) : line.npos, name = c == line.npos ? c : line.rfind(" = asuint(", c), last = line.rfind("))); }\n"), to = name == line.npos ? name : line.rfind("; ", name) + 2;
    if (name == line.npos || last == line.npos || last < c || last + 7 != line.size()) { out += line; continue; }
    const std::string_view behind = line.substr(c + compare.size(), last + 1 - c - compare.size()), place = pair == kCube ? "float3(xy, r), " : "xy, ";  // "xy, asfloat(v1)" or "float3(xy, r), asfloat(v1)"
    if (!behind.starts_with(place)) { out += line, pair = kNone; continue; }
    if (first.empty()) {
      first = line.substr(to, name - to), out += line.substr(0, line.size() - 2), out += pair == kCube ? "gdk_xy = float3(xy, r); }\n" : "gdk_xy = float3(xy, 0.0); }\n";
      continue;
    }
    const std::string sample = std::string(line.substr(name + 10, c - name - 10)) + std::string(compare);
    const auto between = [&](std::string_view part) { return sample + (pair == kCube ? "float3(lerp(gdk_xy.xy, xy, " : "lerp(gdk_xy.xy, xy, ") + std::string(part) + (pair == kCube ? "), r), ref)" : "), ref)"); };
    out += line.substr(0, to), out += "const float ref = ", out += behind.substr(place.size()), out += ", a = asfloat(" + first + ") + " + sample + std::string(place) + "ref); float c = a; ";
    out += (pair == kCube ? "if (gdk_xy.z == r) c = " : "c = ") + between("0.2") + " + " + between("0.8") + "; " + first + " = " + std::string(line.substr(to, name - to)) + " = asuint(0.1 * a + 0.4 * c); }\n";
    ++(pair == kCube ? r.cubes : r.spots), pair = kNone;
  }
  const size_t main = out.find(start);
  r.done = r.widths == 2 && r.spots == 2 && r.cubes == 2 && main != out.npos && out.find(start, main + 1) == out.npos;
  if (!r.done) return r;
  out.insert(main + 1, "static float3 gdk_xy = 0.0;\n");
  hlsl = std::move(out);
  return r;
}
// ---- the calls that this setting starves (d3d12x.cpp, stands_in_call) ---- what glass mirrors, and what the sea does; the groups of 8 x 8 pixels of the picture
inline bool starved(std::string_view key) { return key.starts_with("ebacebc4b198cb8b") || key.starts_with("b64fda7059eb28bf"); }
// (as large as the title draws it: title_size::groups_wide, groups_high)
struct LampTally {
  uint32_t low = 0, full = 0;
  double low_ms = 0, full_ms = 0;
  Every every;
};
inline LampTally g_lamps;  // (replay.cpp's g_lock)
}  // namespace gdk::hle::d3d12x::play_low
