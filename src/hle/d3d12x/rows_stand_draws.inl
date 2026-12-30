// rows_stand_draws.inl (2026-12-28, speed): the rows of draws that stand from picture to picture (rows_stand.inl, GDK_ROWS_STAND). Included by d3d12x.cpp behind SeenRow. All of it under g_compose_lock.
namespace stand {
bool same_row(const SeenRow& a, const SeenRow& b) {
  bool same = a.t == b.t && a.base == b.base && a.none == b.none && a.layers == b.layers && a.lamps == b.lamps && a.refused == b.refused && a.flags == b.flags && a.r8 == b.r8 && a.n == b.n &&
              a.depth_row == b.depth_row && a.image == b.image;
  for (uint32_t k = 0; k < a.n && same; ++k) same = a.e[k].binding == b.e[k].binding && a.e[k].index == b.e[k].index && a.e[k].view == b.e[k].view;
  return same;
}
// GDK_DRAWS_AHEAD_CHECK: a row that stands is worked out all the same, and what comes of it compared. From when it is picked until it is worked out it does not stand, however often it is asked for: a draw asks for the
// rows of a known list, or of a long new one, and then once more when it takes them (Asking).
struct Picked : SeenRow { std::string why; };  // (2026-12-29) why it came to nothing, as it was asked
std::vector<Picked> g_again;  // of this draw: as they were when they were picked
std::string g_why;  // why the last one that was asked came to nothing
bool picked(const SeenRow& s) { return std::any_of(g_again.begin(), g_again.end(), [&](const SeenRow& p) { return p.serial == s.serial; }); }
bool look_again(const SeenRow& s) {
  const uint64_t of = every();
  if (!of) return false;
  static uint64_t x = 0x9E3779B97F4A7C15ull;  // (one in n, and not every n-th: the same rows come in the same order picture after picture)
  if (x ^= x << 13, x ^= x >> 7, x ^= x << 17; (x >> 20) % of) return false;
  // Asked a second time in a picture, a texture whose memory has gone since the last one hands out its old image. The old way asks once: so that is what the second question is to be.
  if (s.none) {
    const uint64_t now = vkhost::present::presented();
    const auto anew = [&](auto& all, const auto& from) {
      for (auto it = all.lower_bound(from); it != all.end() && std::get<0>(it->first) == s.base; ++it) if (it->second.gone == now) it->second.checked_present = now - 1;
    };
    anew(g_tiled_textures, std::tuple<uint64_t, uint32_t, uint32_t, uint32_t>{s.base, 0u, 0u, 0u});
    anew(g_layered_textures, std::tuple<uint64_t, uint32_t, uint32_t, uint32_t, uint32_t>{s.base, 0u, 0u, 0u, 0u});
  }
  return ++g_picked, g_again.push_back(Picked{s, s.none && !s.refused ? g_why : std::string()}), true;  // (a refused one was not asked just now: g_why is another row's)
}
void worked_out(const std::array<uint32_t, 8>& t, bool room) {  // the row of this T# has just been worked out, whatever came of it. `room`: false: the draw's table was full, and it was not looked at
  if (g_again.empty()) return;
  const auto its = std::find_if(g_again.begin(), g_again.end(), [&](const SeenRow& p) { return p.t == t; });
  if (its == g_again.end()) return;
  const Picked was = *its;
  g_again.erase(its);
  if (!room) return;
  ++g_looked;
  const auto it = g_seen_rows.find(seen_row_key(t));
  if (it == g_seen_rows.end() || it->second.serial == was.serial || !same_row(it->second, was))
  {
    const SeenRow* const now = it == g_seen_rows.end() || it->second.serial == was.serial ? nullptr : &it->second;
    differs(std::format("the row of the T# at 0x{:x} (type {}, format {}, {}x{}, {}{}) is another one when it is worked out again: {}", was.base, t[3] >> 28, (t[1] >> 20) & 0x1FF, (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1u,
                        ((t[2] >> 14) & 0x3FFF) + 1u, was.none ? "came to nothing" : was.lamps ? "a lamp's map" : "an array or a volume", was.why.empty() ? "" : ", for: " + was.why.substr(0, 200),
                        !now ? "not remembered at all" : now->none ? "nothing" : now->lamps ? "a lamp's map" : now->layers ? "an array or a volume" : now->composed ? "a surface" : now->sampled_depth ? "a depth buffer" : "a texture"));
  }
}
// A T# of the lamps' pool that comes to nothing for good: its map is larger than a draw may have (draw_depth_array_locked), the size rule refuses the image, and what the title draws into is not read out of its memory.
bool never(const std::array<uint32_t, 8>& t, uint64_t base) {
  const uint32_t format = (t[1] >> 20) & 0x1FF, w = (((t[2] & 0xFFF) << 2) | (t[1] >> 30)) + 1u, h = ((t[2] >> 14) & 0x3FFF) + 1u;
  DepthSlices s;
  return rows_on() && refused_on() && layered_type(t[3] >> 28) && (format == 7 || format == 22) && base == tsharp_address(t.data()) && (format != 7 || over_the_rule(w, h)) && depth_slices_of(t, s) &&
         uint64_t(s.width) * s.height > 1920ull * 1080;
}
// What a row that has just been made is remembered with (execute_draw_fast's `remember`): `im` is the image of an array or a volume, or the lamps' map (`lamps`).
void note(SeenRow& s, const vkhost::compute::Image* im, bool lamps) {
  if (!rows_on()) return;
  if (lamps) return s.lamps = true, s.image = im ? im->image : VK_NULL_HANDLE, void();
  if (!s.none && !s.layers) return;
  s.described = title_description(s.base);
  if (s.layers && im) s.image = im->image;
  DepthSlices slices;
  s.outlasts = !s.refused && s.base == tsharp_address(s.t.data()) && ((s.t[1] >> 20) & 0x1FF) != 5 && !g_depth.peek(s.base) && !g_compose.peek(s.base | 1u) &&
               !(layered_type(s.t[3] >> 28) && depth_slices_of(s.t, slices));
}
bool filled(const ComposeTarget* c) { return c && (c->park.away || (c->cleared && c->image.image)); }  // a surface that a draw would read
}  // namespace stand
// Of a lamp's map: what execute_draw_fast asks for it, at every draw as before (its layers are filled again where their slices have changed). Of one that is refused: whether anything else has come to its address.
bool asked_row_holds_locked(SeenRow& s) {
  if (stand::filled(g_compose.peek(s.base))) return false;
  if (s.refused) return s.described == title_description(s.base) && (++stand::g_tally.refused, true);
  const vkhost::compute::Image* const im = draw_depth_array_locked(s.t);
  return im && im->image == s.image && s.n && im->view == s.e[0].view && (++stand::g_tally.lamps, true);
}
// SeenRow::holds for the rows of draws: one that came to nothing, an array or a volume stands in the next picture, beside a surface made meanwhile, and after another array was replaced, when what execute_draw_fast
// asks for it gives the same again. `things`: play_like::Things of the draw. `look`: GDK_DRAWS_AHEAD_CHECK may pick it. One that fell does not come back by this rule: it is worked out anew, and counted once.
bool draw_row_stands_locked(SeenRow& s, bool things, bool look = true) {
  if (!stand::g_again.empty() && stand::picked(s)) return false;
  if (s.holds()) return !((s.lamps || s.refused) && look && stand::look_again(s));
  if (!s.outlasts || !stand::rows_on()) return false;
  const auto fell = [&] { return s.outlasts = false, ++stand::g_tally.fell, false; };
  const uint64_t now = vkhost::present::presented();
  const ComposeTarget* const c = g_compose.peek(s.base);
  if (c != s.idle || stand::filled(c) || g_depth.peek(s.base) || g_compose.peek(s.base | 1u) || s.described != title_description(s.base)) return fell();
  const uint32_t type = s.t[3] >> 28;
  std::string& why = stand::g_why;
  why.clear();
  const vkhost::compute::Image* im = nullptr;
  if (layered_type(type)) {
    const TsharpFacts f = tsharp_facts(s.t);
    if (f.format == 7 || f.format == 1) im = array_title_texture_locked(f, s.t, why);
    if (!im) im = layered_title_texture_locked(f, s.t, why);
  } else if (type >= 8 && type <= 10) {
    const play_like::Things its(things);
    im = title_texture_locked(s.t, why, nullptr, true);
  }
  if (s.layers && !im) {  // Its memory is gone, and it reads zero from now on, as it would worked out anew. (Not by asking a second time: within the same picture an image that is still there would be handed out.)
    s.none = true, s.layers = false, s.n = 0, s.flags = 0, s.r8 = 0, s.depth_row = false, s.e = {}, s.image = VK_NULL_HANDLE, s.serial = ++g_seen_serial;
    s.present = now, s.made = SeenRow::surfaces(), s.replaced = g_title_replaced;
    return ++stand::g_tally.fell, !(look && stand::look_again(s));
  }
  if (s.none ? im != nullptr : !im || im->image != s.image || !s.n || im->view != s.e[0].view) return fell();
  if (look && stand::look_again(s)) return false;
  s.present = now, s.made = SeenRow::surfaces(), s.replaced = s.layers ? g_layers_replaced : g_title_replaced;
  return ++(s.none ? stand::g_tally.none : stand::g_tally.layers), true;
}
namespace stand {
// How execute_draw_fast asks for the rows of a draw: `known` those of a list it has seen, `of` one by its T# (to put a new list in order), `again` when it takes them, whatever the first answer was.
struct Asking {
  bool things = false;  // play_like::Things of the draw
  uint64_t target = 0;  // what it draws into: such a row is not taken, and not remembered
  bool stands(SeenRow& s) const { return draw_row_stands_locked(s, things, s.base != target); }
  SeenRow* known(SeenRow* s) const { return s && stands(*s) ? s : nullptr; }
  SeenRow* of(const std::array<uint32_t, 8>& t) const {
    SeenRow* const s = firsts::row_of(t);
    return s && stands(*s) ? s : nullptr;
  }
  SeenRow* again(SeenRow* had, const std::array<uint32_t, 8>& t) const { return had && had->t == t && had->holds() ? had : of(t); }
};
struct Working {  // a row of a draw is being worked out: what it comes to, and how long that takes
  uint64_t t0 = __rdtsc();
  Row to = Row::other;
  ~Working() { ++g_tally.made[size_t(to)], g_tally.ticks[size_t(to)] += __rdtsc() - t0; }
};
Row kind_of(const SeenRow& s) {
  return s.refused ? Row::refused : s.lamps ? Row::lamps : s.none ? Row::none : s.composed ? Row::surface : s.sampled_depth ? Row::depth : s.layers ? Row::layers : s.tiled ? Row::title : Row::other;
}
}  // namespace stand
