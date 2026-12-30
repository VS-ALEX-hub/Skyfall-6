#include "hle/vkhost/info_card.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace gdk::hle::vkhost {
namespace {
struct Rgb { float r, g, b; };
// (2026-12-28) The look of the intro: its logo, white on black, and the colours of its stripes (red, yellow, white, cyan, blue). Before: night violet and sunset pink.
constexpr Rgb kPink{255, 214, 64}, kOrange{255, 154, 74}, kChrome{247, 247, 249}, kLilac{150, 152, 160}, kNightTop{15, 15, 17}, kNightEnd{4, 4, 6}, kTile{22, 22, 26}, kEdge{54, 54, 62}, kRed{238, 38, 38};
constexpr Rgb kStripes[] = {{36, 60, 250}, {40, 224, 232}, {247, 247, 249}, {250, 226, 36}, {238, 38, 38}};
Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
Rgb sunset(float t) {  // the intro's stripes, one after the other with a short way between them: blue, cyan, white, yellow, red
  const float at = std::clamp(t, 0.0f, 1.0f) * 4;
  const int k = std::min(3, int(at));
  return mix(kStripes[k], kStripes[k + 1], std::clamp((at - float(k) - 0.35f) / 0.3f, 0.0f, 1.0f));
}
struct Canvas {
  HDC dc = nullptr;
  uint32_t* mask = nullptr;  // GDI draws white text here; its brightness is the coverage
  std::vector<Rgb> px, base;
  HFONT big = nullptr, value = nullptr, body = nullptr, label = nullptr, tiny = nullptr;
  bool ready = false;

  void blend(int x, int y, Rgb c, float a) {
    if (x < 0 || y < 0 || x >= int(kCardW) || y >= int(kCardH) || a <= 0) return;
    Rgb& p = px[size_t(y) * kCardW + x];
    p = mix(p, c, std::min(a, 1.0f));
  }
  // A rounded rectangle, antialiased; colour(x, y) in 0..1 across it.
  template <class F>
  void round_rect(float x0, float y0, float x1, float y1, float r, float alpha, F colour) {
    for (int y = int(y0) - 1; y <= int(y1) + 1; ++y)
      for (int x = int(x0) - 1; x <= int(x1) + 1; ++x) {
        const float cx = float(x) + 0.5f, cy = float(y) + 0.5f;
        const float qx = std::max({x0 + r - cx, cx - (x1 - r), 0.0f}), qy = std::max({y0 + r - cy, cy - (y1 - r), 0.0f});
        const float cover = std::clamp(r - std::sqrt(qx * qx + qy * qy) + 0.5f, 0.0f, 1.0f);
        const float edge = std::clamp(std::min({cx - x0, x1 - cx, cy - y0, y1 - cy}) + 0.5f, 0.0f, 1.0f);
        blend(x, y, colour((cx - x0) / (x1 - x0), (cy - y0) / (y1 - y0)), alpha * std::min(cover, edge));
      }
  }
  int width(HFONT f, const std::wstring& t) {
    SelectObject(dc, f);
    SIZE s{};
    GetTextExtentPoint32W(dc, t.c_str(), int(t.size()), &s);
    return s.cx;
  }
  // Text with its top left at (x, y), at most `max_w` wide (ellipsis), coloured from `top` to `bottom`; returns its width.
  int text(int x, int y, HFONT f, const std::wstring& t, Rgb top, Rgb bottom, int max_w = 0, bool shadow = false) {
    SelectObject(dc, f);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    const int full = width(f, t), w = max_w ? std::min(full, max_w) : full, h = tm.tmHeight;
    const int slant = !max_w && f == big ? 12 : 1;  // an italic glyph leans past its advance width
    const int x1 = std::min<int>(kCardW, x + w + slant + 1), y1 = std::min<int>(kCardH, y + h);
    for (int yy = std::max(0, y); yy < y1; ++yy) std::fill_n(mask + yy * kCardW, kCardW, 0u);
    RECT rc{x, y, x + w + slant, y + h};
    DrawTextW(dc, t.c_str(), int(t.size()), &rc, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | (max_w ? DT_END_ELLIPSIS : 0));
    GdiFlush();
    const float cap0 = float(tm.tmInternalLeading), cap1 = float(tm.tmAscent);
    for (int pass = shadow ? 0 : 1; pass < 2; ++pass)
      for (int yy = std::max(0, y); yy < y1; ++yy)
        for (int xx = std::max(0, x); xx < x1; ++xx) {
          const float a = float(mask[yy * kCardW + xx] & 0xFF) / 255.0f;
          if (a <= 0) continue;
          if (pass == 0) blend(xx + 1, yy + 2, {0, 0, 0}, a * 0.7f);
          else blend(xx, yy, mix(top, bottom, std::clamp((float(yy - y) - cap0) / std::max(1.0f, cap1 - cap0), 0.0f, 1.0f)), a);
        }
    return w;
  }
  int text(int x, int y, HFONT f, const std::wstring& t, Rgb c, int max_w = 0) { return text(x, y, f, t, c, c, max_w); }

  bool init(const std::wstring& banner) {
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), LONG(kCardW), -LONG(kCardH), 1, 32, BI_RGB};
    dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&mask), nullptr, 0);
    if (!dc || !bmp || !mask) return false;
    SelectObject(dc, bmp);
    SetBkMode(dc, TRANSPARENT), SetTextColor(dc, RGB(255, 255, 255));
    auto font = [](int size, int weight, bool italic = false) {
      return CreateFontW(-size, 0, 0, 0, weight, italic, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                         DEFAULT_PITCH | FF_SWISS, L"Bahnschrift");
    };
    big = font(27, FW_BOLD, true), value = font(15, FW_SEMIBOLD), body = font(14, FW_NORMAL), label = font(11, FW_SEMIBOLD), tiny = font(9, FW_SEMIBOLD);
    // The still part, drawn once: the night body, the artwork fading into it.
    px.assign(size_t(kCardW) * kCardH, {});
    for (uint32_t y = 0; y < kCardH; ++y)
      for (uint32_t x = 0; x < kCardW; ++x) px[size_t(y) * kCardW + x] = mix(kNightTop, kNightEnd, float(y) / kCardH);
    constexpr int kArtW = 132, kArtH = 32;
    std::vector<uint32_t> art;
    if (HBITMAP pic = HBITMAP(LoadImageW(nullptr, banner.c_str(), IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE | LR_CREATEDIBSECTION))) {
      BITMAP b{};
      GetObjectW(pic, sizeof b, &b);
      if (b.bmWidth == kArtW && b.bmHeight == kArtH) {
        HDC src = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(src, pic);
        BitBlt(dc, 0, 0, kArtW, kArtH, src, 0, 0, SRCCOPY), GdiFlush();
        art.assign(mask, mask + size_t(kCardW) * kArtH);
        SelectObject(src, old), DeleteDC(src);
      }
      DeleteObject(pic);
    }
    // The logo at the top left: only its light is laid on the body, so that its black needs no edge.
    for (int y = 0; y < kArtH && !art.empty(); ++y)
      for (int x = 0; x < kArtW; ++x) {
        const uint32_t v = art[size_t(y) * kCardW + x];
        const Rgb c{float(v >> 16 & 255), float(v >> 8 & 255), float(v & 255)};
        blend(x + 8, y, c, std::clamp((std::max({c.r, c.g, c.b}) - 26) / 70, 0.0f, 1.0f));
      }
    base = px;
    return ready = big && value && body && label;
  }
};
std::wstring clock_text(double s) {
  const uint64_t t = uint64_t(std::max(0.0, s));
  return t >= 3600 ? std::format(L"{}:{:02}:{:02}", t / 3600, t / 60 % 60, t % 60) : std::format(L"{}:{:02}", t / 60, t % 60);
}
// Below 10 fps a decimal matters (0.4 and 1.4 are very different), above it does not.
std::wstring rate_text(double v) { return v <= 0 ? L"--" : v < 9.95 ? std::format(L"{:.1f}", v) : std::format(L"{:.0f}", std::min(v, 999.0)); }
std::wstring time_text(double ms) { return ms <= 0 ? L"--" : ms < 1000 ? std::format(L"{:.0f} ms", ms) : std::format(L"{:.1f} s", ms / 1000); }
}  // namespace

bool render_info_card(const CardData& d, std::vector<uint8_t>& bgra) {
  static Canvas c;
  static bool tried = false;
  if (!tried) tried = true, c.init(d.banner_path);
  if (!c.ready) return false;
  c.px = c.base;
  // (2026-12-28) A strip along the top edge, as the menu bar of a Mac: the logo and the figures at the left, memory, times and the clock at the right, a line in the intro's colours below.
  constexpr int kMid = (int(kCardH) - 2) / 2;
  const auto at = [&](HFONT f) { return kMid - (f == c.big ? 16 : f == c.value ? 9 : f == c.body ? 8 : 6); };  // so that every size stands on the same middle
  const auto gap = [&](int x) { for (int y = kMid - 8; y < kMid + 8; ++y) c.blend(x, y, kChrome, 0.16f); };
  for (int k = 0; k < int(kCardW); ++k) for (int y = int(kCardH) - 2; y < int(kCardH); ++y) c.blend(k, y, sunset(float(k) / kCardW), 0.95f);
  const double ms = d.fps > 0 ? 1000.0 / d.fps : 0;
  const bool smooth = d.fps >= 29, playable = d.fps >= 20, slow = d.fps >= 5;
  const Rgb state = d.fps <= 0 ? kLilac : smooth ? Rgb{120, 230, 190} : playable ? kOrange : slow ? kPink : kRed;
  // Left. Every figure has a fixed place, so that nothing jumps when a number grows.
  int x = 150;
  gap(x - 6);
  {  // who makes it move, as in the intro: two lines of the same width beside the logo
    const auto spaced = [&](HFONT f, int y, const std::wstring& t, Rgb col, int wide) {
      int sum = 0;
      for (const wchar_t ch : t) sum += c.width(f, std::wstring(1, ch));
      const float step = float(wide - sum) / float(t.size() - 1);
      float at_x = float(x + 4);
      for (const wchar_t ch : t) at_x += float(c.text(int(at_x + 0.5f), y, f, std::wstring(1, ch), col)) + step;
    };
    spaced(c.tiny, kMid - 12, L"POWERED BY", kLilac, 74), spaced(c.value, kMid - 3, L"BOLIDE", kChrome, 74);
  }
  x += 98;
  gap(x - 10);
  c.round_rect(float(x), float(kMid - 4), float(x + 8), float(kMid + 4), 4, 1, [&](float, float) { return state; });
  const int wide = c.text(x + 15, at(c.big), c.big, rate_text(d.fps), kChrome, d.fps <= 0 ? kLilac : Rgb{176, 178, 188}, 0, true);  // tilted, as on the card before
  c.text(x + 23 + wide, at(c.label), c.label, L"FPS", kLilac);
  x += 104;
  const auto figure = [&](const wchar_t* name, const std::wstring& v, int wide) {
    gap(x - 8);
    c.text(x + c.text(x, at(c.label), c.label, name, kLilac) + 6, at(c.value), c.value, v, kChrome);
    x += wide;
  };
  figure(L"FRAME", time_text(ms), 118), figure(L"AVERAGE", rate_text(d.average), 106), figure(L"1% LOW", rate_text(d.low), 100);
  gap(x - 8);
  {  // the frame times of the last pictures, small
    const int gw = 2 * int(kCardBars), gh = int(kCardH) - 10;
    float worst = 0;
    for (uint32_t k = kCardBars - std::min(d.frames, kCardBars); k < kCardBars; ++k) worst = std::max(worst, d.frame_ms[k]);
    float top = 50;
    for (float s : {50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f, 30000.f, 60000.f})
      if (top = s; worst <= s) break;
    for (uint32_t k = kCardBars - std::min(d.frames, kCardBars); k < kCardBars; ++k) {
      const float h = std::clamp(d.frame_ms[k] / top, 0.04f, 1.0f) * float(gh);
      for (int y = 0; y < int(h); ++y) c.blend(x + int(k) * 2, int(kCardH) - 5 - y, sunset(float(y) / float(gh)), 0.95f);
    }
    c.text(x + gw + 8, at(c.label), c.label, time_text(top), kLilac);
    x += gw + 58;
  }
  // Right, from the edge inwards.
  int r = int(kCardW) - 14;
  SYSTEMTIME now;
  GetLocalTime(&now);
  const std::wstring clock = std::format(L"{:02}:{:02}", now.wHour, now.wMinute);
  c.text(r - c.width(c.value, clock), at(c.value), c.value, clock, kChrome);
  r -= 56, gap(r);
  const auto pair = [&](const wchar_t* name, const std::wstring& v, int wide) {
    r -= wide;
    c.text(r + 10 + c.text(r + 10, at(c.label), c.label, name, kLilac) + 6, at(c.body), c.body, v, kChrome);
    gap(r);
  };
  pair(L"SESSION", clock_text(d.session_seconds), 126);
  {  // memory against the real limit
    const double cap = d.ram_cap_gb > 0 ? d.ram_cap_gb : 16;
    const float part = float(std::clamp(d.ram_gb / cap, 0.0, 1.0));
    const bool tight = d.ram_cap_gb > 0 && part > 0.9f;
    r -= 262;
    const float x0 = float(r + 66), x1 = x0 + 110;
    c.text(r + 10, at(c.label), c.label, L"MEMORY", kLilac);
    c.round_rect(x0, float(kMid - 4), x1, float(kMid + 4), 4, 1, [](float, float) { return Rgb{44, 44, 50}; });
    if (part > 0.05f) c.round_rect(x0, float(kMid - 4), x0 + std::max(8.0f, (x1 - x0) * part), float(kMid + 4), 4, 1, [&](float t, float) { return tight ? kRed : sunset(t * part); });
    c.text(int(x1) + 8, at(c.body), c.body, d.ram_cap_gb > 0 ? std::format(L"{:.1f} / {:.0f} GB", d.ram_gb, d.ram_cap_gb) : std::format(L"{:.1f} GB", d.ram_gb), tight ? kRed : kChrome);
    gap(r);
  }
  // The laptop: memory it has left (under 3 GB the game is ended soon), its processor, its battery.
  if (d.free_gb >= 0) {
    r -= 112;
    c.text(r + 10 + c.text(r + 10, at(c.label), c.label, L"FREE", kLilac) + 6, at(c.body), c.body, std::format(L"{:.1f} GB", d.free_gb), d.free_gb < 3 ? kRed : d.free_gb < 4 ? kPink : kChrome);
    gap(r);
  }
  if (d.cpu >= 0) pair(L"CPU", std::format(L"{:.0f} %", std::min(100.0, d.cpu)), 88);
  if (d.battery >= 0) {
    r -= 92;
    const float x0 = float(r + 12), y0 = float(kMid - 6), full = 22;
    const Rgb col = d.battery <= 10 ? kRed : d.battery <= 25 ? kPink : kChrome;
    c.round_rect(x0, y0, x0 + full + 4, y0 + 12, 3.5f, 0.75f, [&](float, float) { return kLilac; });
    c.round_rect(x0 + 1, y0 + 1, x0 + full + 3, y0 + 11, 2.5f, 1, [&](float, float) { return kNightTop; });
    c.round_rect(x0 + full + 5, y0 + 4, x0 + full + 7, y0 + 8, 1, 0.75f, [&](float, float) { return kLilac; });
    c.round_rect(x0 + 2, y0 + 2, x0 + 2 + std::max(2.0f, full * float(std::min(100, d.battery)) / 100), y0 + 10, 1.5f, 1, [&](float, float) { return col; });
    if (d.plugged) {  // a flash over it: the charger is in
      constexpr const char* bolt[] = {"...##.", "..##..", ".####.", "..##..", ".##...", ".#...."};
      for (int yy = 0; yy < 6; ++yy) for (int xx = 0; xx < 6; ++xx) if (bolt[yy][xx] == '#') c.blend(int(x0) + 10 + xx, int(y0) + 3 + yy, kPink, 1);
    }
    c.text(r + 46, at(c.body), c.body, std::format(L"{} %", d.battery), col);
    gap(r);
  }
  {  // The middle: the build's note for the first 20 seconds, then how the game draws, as a small sign.
    if (!d.flat && !d.note.empty() && d.session_seconds < 20) {
      const int w = std::min(c.width(c.body, d.note), r - x - 24);
      if (w > 60) c.text(x + (r - x - w) / 2, at(c.body), c.body, d.note, kChrome, w);
    } else {
      const std::wstring sign = d.flat ? L"FLAT VIEW  ·  F9 GOES BACK"
                                       : std::wstring(d.low_graphics ? L"LOW GRAPHICS" : L"NORMAL GRAPHICS") + (d.inside ? std::format(L"  ·  {}p", d.inside) : L"");
      const int w = c.width(c.label, sign) + 20;
      if (r - x > w + 20) {
        const int x0 = x + (r - x - w) / 2;
        c.round_rect(float(x0), float(kMid - 10), float(x0 + w), float(kMid + 10), 10, 1, [&](float, float) { return d.flat ? kChrome : d.low_graphics ? Rgb{250, 226, 36} : Rgb{40, 224, 232}; });
        c.text(x0 + 10, at(c.label), c.label, sign, {10, 10, 12});
      }
    }
  }
  bgra.resize(size_t(kCardW) * kCardH * 4);
  for (size_t i = 0; i < c.px.size(); ++i) {
    bgra[i * 4] = uint8_t(c.px[i].b + 0.5f), bgra[i * 4 + 1] = uint8_t(c.px[i].g + 0.5f), bgra[i * 4 + 2] = uint8_t(c.px[i].r + 0.5f), bgra[i * 4 + 3] = 255;
  }
  return true;
}
}  // namespace gdk::hle::vkhost
