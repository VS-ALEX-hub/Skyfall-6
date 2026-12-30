  // table_bench.inl (2026-12-29), part of split_bench.inl: draws with some fifty textures, most of them out of one table that all draws share, as the title's surfaces have them (table_mend.inl): textures of the
  // table and of the draws become others, images go and come back, surfaces stand among them, the draw's own target, too. The lists mended against the same lists put together anew: the same words to the driver, the same pictures.
  {
    const auto was = std::tuple{w.x, w.known, w.mesh_share, w.computing, w.large, w.owns, w.commons};
    const auto kinds_were = std::exchange(w.kinds, w.with_many);
    const auto memory_was = w.as_it_was;
    w.computing = false, w.large = false, w.owns = 24, w.commons = 2, w.known = 60;
    const auto forgotten = [] {
      std::lock_guard g(g_compose_lock);
      g_seen_lists.clear(), g_seen_rows.clear(), ++g_seen_cleared;
    };
    // what a T# of the tables can be: a texture; from kTextures on a surface as it is, from kTextures + kColours on one read by another format (nothing)
    const auto tsharp = [&](uint32_t what) {
      const bool surface = what >= DrawWorld::kTextures, other = what >= DrawWorld::kTextures + DrawWorld::kColours;
      const uint32_t c = (what - DrawWorld::kTextures) % DrawWorld::kColours, format = !surface ? 56u : (c == 1 || c == 3) != other ? 71u : 56u;
      const uint64_t at = surface ? w.base + DrawWorld::kSurfaces + uint64_t(c) * 0x200000 : w.base + DrawWorld::kPictures + uint64_t(what) * 0x10000;
      return std::array<uint32_t, 8>{uint32_t(at >> 8), format << 20 | uint32_t(at >> 40) | 3u << 30, surface ? 63u | 127u << 14 : 15u | 63u << 14, 0xFACu | 9u << 28, 0u, 0u, 0u, 0u};
    };
    // (the review) The programs that find a texture at run time have been told of all there are, some 58, so that none asks the processor for one: when an answer comes hangs on the clock.
    const auto offer = [&] {
      std::vector<std::array<uint32_t, 8>> all_there;
      for (uint32_t k = 0; k < DrawWorld::kTextures + 2 * DrawWorld::kColours; ++k) all_there.push_back(tsharp(k));
      size_t told = 0;
      std::lock_guard g(g_compose_lock);
      for (const auto& x : w.kinds) if (LeanOpen& o = lean_draw_pso(x.pso->id).s[1].open; o.has_open) lean_open_offer(o, all_there, 96), told += o.open.size() == all_there.size();
      return told;
    };
    size_t there = 0;
    for (int k = 0; k < 1200 && there < w.kinds.size(); ++k) {  // (its programs are larger than the others': some seconds with an empty store)
      play(w.list(60, false, true), 0, false, false), offer();
      std::lock_guard g(g_compose_lock);
      there = 0;
      for (const auto& [pso, n] : g_mesh_space.finds) finds.try_emplace(pso, n);
      for (const auto& x : w.kinds) there += lean_draw_quick(x.pso->id) && lean_draw_pso(x.pso->id).facts.load() && (!x.mesh || finds.contains(x.pso->id));
      if (there < w.kinds.size()) Sleep(50);
    }
    check(there == w.kinds.size(), std::format("mended lists: {} of {} programs with many textures have their fast form", there, w.kinds.size()));
    const auto words_of = [&](uint32_t view, bool beside) { return reinterpret_cast<uint32_t*>(w.as_it_was.data() + DrawWorld::kTables + size_t(view) * 512) + (beside ? 64 : 0); };
    const auto name = [&](uint32_t view, bool beside, uint32_t what) {  // the T# there is this one now
      const auto t = tsharp(what);
      std::copy(t.begin(), t.end(), words_of(view, beside));
    };
    const auto another = [&](bool in_table) {  // one of the draws' own, or one of the table's
      const uint32_t view = in_table ? DrawWorld::kViews / 2 + w.next(28) : w.next(w.owns), what = w.next(12);
      name(view, w.next(2), what < 10 ? w.next(DrawWorld::kTextures) : DrawWorld::kTextures + w.next(2 * DrawWorld::kColours));
    };
    const auto let_go = [&](uint32_t of) {  // one in `of` of the textures' images goes, as for want of room
      std::lock_guard g(g_compose_lock);
      uint64_t n = 0;
      for (auto& [key, t] : g_tiled_textures) if (t.image.image && std::get<0>(key) >= w.base && std::get<0>(key) < w.base + DrawWorld::kRoom && !w.next(of)) let_tiled_go_locked(t), ++n;
      return n;
    };
    const auto next_picture = [] {
      std::lock_guard g(g_compose_lock);
      mend::forget();
      for (auto& [key, l] : g_seen_lists) if (l.kept) l.kept->present = ~0ull;
    };
    struct Aside { decltype(g_seen_lists) lists; decltype(g_seen_rows) rows; uint64_t cleared; uint32_t slots; };  // what is known of the lists, put away while the same is drawn without it, and given back
    const auto aside = [] {
      std::lock_guard g(g_compose_lock);
      Aside a{std::move(g_seen_lists), std::move(g_seen_rows), g_seen_cleared, mend::g_slots};
      g_seen_lists.clear(), g_seen_rows.clear(), ++g_seen_cleared;
      return a;  // (moved: the lists point into the rows)
    };
    const auto back = [](Aside&& a) {
      std::lock_guard g(g_compose_lock);
      g_seen_lists = std::move(a.lists), g_seen_rows = std::move(a.rows), ++g_seen_cleared, firsts::hints_gone(), mend::forget();  // (a number nobody has had yet)
      for (auto& [key, l] : g_seen_lists) l.cleared = l.cleared == a.cleared ? g_seen_cleared : 0;
      mend::g_slots_of = g_seen_cleared, mend::g_slots = a.slots;
    };
    uint64_t tapes = 0, shots = 0, n = 0, words = 0, clocked = 0, gone = 0, unfit = 0;
    size_t told = ~size_t(0);
    uint64_t went_within = 0, said = 0, stale = 0, unwatched = 0, open_said = 0;  // (the review) images that went in the middle of a picture; lists that are said to hold after it; rows of theirs that do not; lists whose rows of surfaces are not all watched; mended ones with a table of images found at run time
    std::string where;
    mend::Tally sum;
    const auto counted = [&](const auto& run) {
      mend::g_tally = {};
      const Came c = run();
      const mend::Tally& t = mend::g_tally;
      sum.whole += t.whole, sum.own += t.own, sum.last += t.last, sum.worked += t.worked, sum.uses_kept += t.uses_kept, sum.uses_gone += t.uses_gone, sum.tables += t.tables, sum.stood += t.stood, sum.asked += t.asked;
      for (size_t k = 0; k < t.why.size(); ++k) sum.why[k] += t.why[k];
      if (t.no_row[0]) sum.no_row = t.no_row;
      return c;
    };
    const uint64_t compared = mend::g_compared, other = mend::g_other, every_was = std::exchange(stand::g_test_every, 5);
    for (uint32_t k = 0; k < 40; ++k) {
      w.commons = 1 + k % 3, w.known = 50 * (k % 3);
      if (k % 10 == 9) w.as_it_was = memory_was;
      const auto r = w.list(80 + w.next(120), false, false);
      mend::g_test = 1, forgotten();
      play(r, 0, false, false), play(r, 0, false, false);
      for (int step = 0; step < 4; ++step) {
        told = std::min(told, offer());
        for (uint32_t c = w.next(5); c--;) another(false);
        for (uint32_t c = step ? w.next(3) : 0; c--;) another(true);
        if (k % 4 == 3) gone += let_go(step ? 12 : 3);
        Aside a = aside();
        mend::g_test = 0, play(r, 0, false, false), forgotten();  // (the images that are to be made and sent are there from here on)
        const uint64_t not_lean = g_lean_not.load();
        const Came anew = play(r, 0, false, true);
        back(std::move(a)), next_picture();
        mend::g_test = 1;
        const int way = int(k % 5 == 4);
        const Came mended = counted([&] { return play(r, way, false, true); });
        const bool fit = g_lean_not.load() == not_lean;  // else a program of them was still being compiled: its draws went the old way in one of the two, or were not there yet
        unfit += !fit, ++n, shots += fit && !(mended.pictures == anew.pictures);
        if (!fit && unfit < 80) Sleep(500);  // (it takes 6 to 20 s once, with a store that lacks it)
        if (w.by_the_clock || !fit) ++clocked;
        else if (++words; mended.tape != anew.tape && !as_now(r, false, 0, mended.tape) && ++tapes && where.empty()) where = std::format("list {}, step {}: {}", k, step, tapes_apart(anew.tape, mended.tape));
        // (2026-12-30, the review) The same picture goes on, and images go in the middle of it: the stamps of all other rows stand, theirs must not. An old view shows the same texture until its image is destroyed, so no
        // picture tells: what is asked is whether every row of the lists that are said to hold does.
        if (step & 1) {
          went_within += let_go(8);
          play(r, 0, false, false);
          std::lock_guard g(g_compose_lock);
          for (auto& [key, l] : g_seen_lists) {
            if (!l.kept || l.cleared != g_seen_cleared || l.kept->present != vkhost::present::presented() || l.kept->replaced != g_title_replaced || l.kept->dropped != g_tiled_dropped) continue;
            ++said, open_said += l.kept->mended && std::any_of(l.kept->uses.begin(), l.kept->uses.end(), [](const auto& u) { return !u->mesh && u->s[1].open_key; });
            unwatched += l.kept->watch.size() != size_t(std::count_if(l.rows.begin(), l.rows.end(), [](const SeenList::Row& x) { return x.row && mend::asked_each_time(*x.row); }));
            // A row that was made anew with the same image (a draw in the old form does that, while its program is still being compiled: a store that lacks pso 9017) is no old view: then the list has to name just what the row names now.
            const auto names_it = [&](size_t at, const SeenRow& s) {
              LeanRowsKept k = *l.kept;
              if (at >= k.at.size() || (k.at[at] == mend::kNone) != s.none) return false;
              if (s.none) return true;
              const uint32_t e = k.at[at];
              mend::write(k, e, s);
              return std::equal(&k.entries[size_t(e) * 4], &k.entries[size_t(e) * 4] + 4, &l.kept->entries[size_t(e) * 4]) && k.sampled[e] == l.kept->sampled[e] && k.storage[e] == l.kept->storage[e];
            };
            for (size_t at = 0; at < l.rows.size(); ++at) if (SeenRow* const s = l.rows[at].row) {
              const bool other = s->serial != l.kept->serials[at];
              if (const bool holds = s->holds(); (!holds || (other && !names_it(at, *s))) && stale++ < 6)
                std::printf("  a row that does not: list %u step %d, T# 0x%08x %08x, serial %llu said %llu, holds %d, of %d depth %d idle %d tiled %d none %d layers %d, described %d, slot %u\n", k, step, s->t[0], s->t[1], (unsigned long long)s->serial, (unsigned long long)l.kept->serials[at], holds,
                            s->of != nullptr, s->depth != nullptr, s->idle != nullptr, s->tiled != nullptr, s->none, s->layers, s->described == title_description(s->base), s->slot);
            }
          }
        }
      }
    }
    stand::g_test_every = every_was;
    std::string why;
    for (size_t k = 0; k < sum.why.size(); ++k) if (sum.why[k]) why += std::format("; {} {}", sum.why[k], mend::kWhy[k]);
    std::printf("  mended lists: %llu replays: %llu lists stood, %llu mended, %llu made from the last of their program, %llu of both behind rows that were worked out first; forms kept %llu times, looked for %llu; rows by their stamp %llu, asked %llu; "
                "%llu images let go; compared %llu, %llu otherwise; %llu tapes of %llu and %llu pictures differ; not mended%s%s%s\n", (unsigned long long)n, (unsigned long long)sum.whole, (unsigned long long)sum.own, (unsigned long long)sum.last,
                (unsigned long long)sum.worked, (unsigned long long)sum.uses_kept, (unsigned long long)sum.uses_gone, (unsigned long long)sum.stood, (unsigned long long)sum.asked, (unsigned long long)gone,
                (unsigned long long)(mend::g_compared - compared), (unsigned long long)(mend::g_other - other), (unsigned long long)tapes, (unsigned long long)words, (unsigned long long)shots, why.c_str(), sum.no_row[0] ? "; the last row: " : "", sum.no_row.data());
    if (unfit) std::printf("  mended lists: %llu of these replays were not compared: a program was still being compiled\n", (unsigned long long)unfit);
    check(!tapes && !shots && unfit < n / 2, std::format("mended lists: {} of {} tapes and {} of {} pictures differ from the same put together anew; {}", tapes, words, shots, n, where));
    check(went_within > 100 && said > 1000 && !stale && !unwatched, std::format("mended lists: {} images went in the middle of a picture; {} rows of {} lists that are said to hold do not, {} lists have a surface nobody asks about", went_within, stale, said, unwatched));
    check(told == 2 && open_said > 100 && sum.tables > 20, std::format("mended lists: {} programs find textures at run time, {} mended lists have a table of theirs, {} tables were made anew for a list mended in its place", told, open_said, sum.tables));
    {  // (the review) what a stamp falls with: its image, its record, its row made anew, a surface that comes, a new picture; and which rows have none
      mend::g_test = 1;
      play(w.list(120, false, false), 0, false, false);
      std::lock_guard g(g_compose_lock);
      mend::forget(), mend::turn();
      std::vector<std::pair<uint64_t, SeenRow*>> some;
      uint64_t others = 0, wrongly = 0;
      for (auto& [key, s] : g_seen_rows) {
        if (!s.holds()) continue;
        mend::stamp(s);
        if (s.tiled && s.slot) some.push_back({key, &s});
        else if (s.of || s.depth || s.idle || s.lamps || s.refused || s.layers) ++others, wrongly += mend::stands(s.slot, s.serial);
      }
      const auto standing = [&] { return size_t(std::count_if(some.begin(), some.end(), [](const auto& x) { return mend::stands(x.second->slot, x.second->serial); })); };
      const auto again = [&] { mend::turn(); for (const auto& [key, s] : some) if (s->holds()) mend::stamp(*s); return standing(); };
      const size_t all = standing();
      check(all == some.size() && all > 20 && others && !wrongly, std::format("stamps: {} of {} rows of textures have one, {} of {} rows of surfaces", all, some.size(), wrongly, others));
      if (all > 20) {
        SeenRow &one = *some[0].second, copy = *some[1].second;
        const uint64_t was = copy.serial;
        copy.serial = ++g_seen_serial, mend::keep_row(some[1].first, copy);
        const bool anew = !mend::stands(some[1].second->slot, was) && !mend::stands(some[1].second->slot, copy.serial) && standing() == all - 1;
        const VkImage its = one.image;
        size_t named = 0;  // (more than one T# may name it)
        for (const auto& [key, s] : some) named += s->image == its;
        let_tiled_go_locked(*one.tiled);
        const size_t left = standing();
        check(anew && !mend::stands(one.slot, one.serial) && left + named + 1 <= all + 1 && left + named + 4 >= all, std::format("stamps: one row was made anew, one image went: {} of {} stand, {} named it", left, all, named));
        const uint64_t base = w.base + DrawWorld::kRoom + 0x7000000;
        const size_t before = again();
        g_compose[base] = std::make_unique<ComposeTarget>(), mend::turn();
        const size_t surface = standing(), after = again();
        g_compose.erase(base), ++g_tiled_dropped, g_tiled_last.slot = nullptr, mend::turn();
        const size_t dropped = standing();
        for (const auto& [key, s] : some) s->dropped = g_tiled_dropped, s->made = SeenRow::surfaces();
        const size_t at_last = again();
        mend::forget(), mend::turn();
        check(before > 20 && !surface && after == before && !dropped && at_last == before && !standing(),
              std::format("stamps: {} stand, {} once a surface came, {} asked again, {} once a record went, {} asked again, {} in the next picture", before, surface, after, dropped, at_last, standing()));
      }
    }
    check(mend::g_other == other && mend::g_compared > compared + 20, std::format("mended lists: {} compared with the old way, {} came out otherwise", mend::g_compared - compared, mend::g_other - other));
    check(sum.own > 20 && sum.last > 100 && sum.worked > 10 && sum.whole > 100, std::format("mended lists: {} mended, {} made from the last of their program, {} behind rows worked out first, {} stood", sum.own, sum.last, sum.worked, sum.whole));
    {  // GDK_PLAY_SPARE_MB: the running scene by numbers (evict_textures_locked's rule): 430 MiB that every picture names, and in each picture 20 MiB more of things that rest for `rest` pictures and are drawn again (play_see.h)
      constexpr uint64_t kMiB = 1ull << 20;
      const auto made_again = [&](uint64_t spare, uint64_t rest) {
        std::vector<uint64_t> used(rest + 1, 0);  // the picture each of the resting groups was named in last; 0: its textures are not there
        uint64_t made = 0, most = 0;
        for (uint64_t now = 1; now <= 60; ++now) {
          uint64_t total = 430 * kMiB, named = total;
          for (const uint64_t u : used) if (u) total += 20 * kMiB, named += u + 2 < now ? 0 : 20 * kMiB;
          if (total > 448 * kMiB)
            for (const uint64_t left = textures_left(named, 448 * kMiB, spare); total > left;) {
              uint64_t* oldest = nullptr;
              for (uint64_t& u : used) if (u && u + 2 < now && (!oldest || u < *oldest)) oldest = &u;
              if (!oldest) break;
              *oldest = 0, total -= 20 * kMiB;
            }
          most = std::max(most, total);
          uint64_t& its = used[now % used.size()];
          made += now > 30 && !its, its = now;
        }
        return std::pair{made, most / kMiB};
      };
      const auto [all, held] = made_again(0, 2);
      const auto [none, more] = made_again(96 * kMiB, 2);
      const auto [late, much] = made_again(96 * kMiB, 4);
      check(all == 30 && !none && !late && more <= held + 96 && much <= held + 96, std::format("textures: of what rests for two pictures {} of 30 groups were made again with nothing to spare, {} with 96 MiB, {} of what rests for four; {}, {} and {} MiB held", all, none, late, held, more, much));
    }
    {  // more than eight wrong ones, and it ends by itself; what was mended is forgotten
      w.as_it_was = memory_was, w.commons = 1, w.known = 100, mend::g_test = 1, forgotten();
      const auto r = w.list(100, false, false);
      play(r, 0, false, false), another(false), another(true), play(r, 0, false, false);
      std::lock_guard g(g_compose_lock);
      const auto mended_lists = [] { return std::count_if(g_seen_lists.begin(), g_seen_lists.end(), [](const auto& l) { return l.second.kept && l.second.kept->mended; }); };
      const auto were = std::pair{mend::g_other, mend::g_compared};
      const auto before = mended_lists();
      mend::g_test = -1, mend::g_other = 0, mend::g_compared = 2000;
      for (int k = 0; k < 10; ++k) mend::came_out_otherwise(9015, 1, 2);
      const bool stays = !mend::g_off;
      mend::came_out_otherwise(9015, 1, 2);
      check(stays && mend::g_off && !mend::on() && before > 0 && !mended_lists(), std::format("mended lists: ten of 2,000 came out otherwise and it went on, eleven and it ended; {} mended ones, then {}", before, mended_lists()));
      mend::g_off = false, std::tie(mend::g_other, mend::g_compared) = were;
    }
    {  // what it is worth: 600 draws of 150 materials with one table
      w.as_it_was = memory_was, w.commons = 1, w.owns = 90, w.known = 100;
      const auto r = w.list(600, false, false);
      for (const bool cold : {false, true}) {  // cold: another thread on this very core reads 32 MiB round and round, so that rows, lists and records come out of memory, as they do beside the title
        std::array<std::array<double, 5>, 2> ms{};
        std::atomic<bool> over{!cold};
        std::atomic<uint64_t> sum_of{0};
        const DWORD_PTR all_cores = cold ? SetThreadAffinityMask(GetCurrentThread(), 1ull << 2) : 0;
        std::thread thief([&] {
          if (over) return;
          SetThreadAffinityMask(GetCurrentThread(), 1ull << 3);
          std::vector<uint64_t> much(4ull << 20, 1);
          uint64_t x = 0;
          while (!over) for (size_t k = 0; k < much.size() && !over; k += 8) x += much[k];
          sum_of += x;
        });
        std::array<std::array<firsts::Each, 7>, 2> each{};  // by way and class of list (rows_ahead.inl: kClasses)
        const uint64_t ticks0 = __rdtsc();
        const auto clock0 = std::chrono::steady_clock::now();
        const auto run = [&](int way, size_t what) {
          firsts::g_each = {};
          ms[size_t(way)][what] += counted([&] { return play(r, 0, false, false); }).ms / 10;
          for (size_t c = 0; c < 7; ++c) each[size_t(way)][c].n += firsts::g_each[c].n, each[size_t(way)][c].ticks += firsts::g_each[c].ticks;
        };
        for (int k = 0; k < 10; ++k)
          for (const int way : {0, 1}) {
            mend::g_test = way;
            forgotten(), run(way, 0);        // every list new
            run(way, 1);                     // all of them at hand
            next_picture(), run(way, 2);     // every row looked at
            name(DrawWorld::kViews / 2 + 3, true, uint32_t(k * 2 + way) % DrawWorld::kTextures), run(way, 3);  // one place of the common table is another: every list is new
            let_go(10), next_picture(), run(way, 4);  // one image in ten was let go
          }
        over = true, thief.join();
        const double per_us = double(__rdtsc() - ticks0) / std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - clock0).count();
        std::string by;
        constexpr const char* kClass[] = {"without a list", "at hand", "a look at each row", "put together again", "some rows worked out", "new", "mended"};
        for (const size_t c : {5, 4, 3, 6, 2, 1}) {
          by += std::format("{} {}", by.empty() ? "" : ",", kClass[c]);
          for (const auto& w2 : each) by += w2[c].n ? std::format(" {:.1f} ({})", double(w2[c].ticks) / per_us / double(w2[c].n), w2[c].n) : std::string(" -");
        }
        std::printf("  mended lists: us a draw by what its list came to (and how many), put together anew and mended:%s\n", by.c_str());
        if (all_cores) SetThreadAffinityMask(GetCurrentThread(), all_cores);
        std::printf("  mended lists: 600 draws with some fifty textures%s, ms, put together anew and mended: every list new %.2f %.2f, all at hand %.2f %.2f, every row looked at %.2f %.2f, one place of the table another %.2f %.2f, one image in ten gone %.2f %.2f\n",
                    cold ? ", the caches taken by another thread of the same core" : "", ms[0][0], ms[1][0], ms[0][1], ms[1][1], ms[0][2], ms[1][2], ms[0][3], ms[1][3], ms[0][4], ms[1][4]);
      }
      if (std::getenv("GDK_TABLE_STEPS")) {  // for the line "a draw, us each of the last 4096" of the log: all at hand, nothing else between
        mend::g_test = 1;
        double all = 0;
        for (int k = 0; k < 40; ++k) all += play(r, 0, false, false).ms;
        std::printf("  mended lists: 40 times 600 draws with everything at hand: %.2f ms each\n", all / 40);
      }
    }
    mend::g_test = -1, forgotten();
    w.as_it_was = memory_was, w.kinds = kinds_were;
    std::tie(w.x, w.known, w.mesh_share, w.computing, w.large, w.owns, w.commons) = was;
  }
