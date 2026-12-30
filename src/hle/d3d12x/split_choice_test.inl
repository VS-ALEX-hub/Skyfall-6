// split_choice_test.inl (2026-12-29), part of split_test.inl: the choice of split_choice.h with made-up pictures. What a picture takes is known here, so it is known what the answer has to be.
void split_choice_test(const std::function<void(bool, const std::string&)>& check) {
  using namespace split_choice;
  uint64_t x = 0x9E3779B97F4A7C15ull;
  const auto chance = [&] { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return double(x >> 40) / double(1 << 24); };
  struct Scene { double draws, fixed, each, gain, lists, idle; };  // a picture: fixed + each * draws ms, less by `gain` with the second thread
  struct Played { uint32_t with = 0, pictures = 0; double ms = 0, best = 0; };
  double t = 1000;
  // Pictures of a scene; `noise`: each is longer or shorter by up to so much, and its number of draws moves by 15 %.
  const auto play = [&](Choice& c, const Scene& s, double seconds, double noise) {
    Played r;
    for (const double end = t + seconds * 1000; t < end;) {
      Picture p;
      p.draws = uint32_t(s.draws * (0.85 + 0.3 * chance())), p.second = c.wants, p.idle = s.idle;
      const double one = (s.fixed + s.each * p.draws) * (1 - noise + 2 * noise * chance());
      p.ms = p.second ? one * (1 - s.gain) : one;
      if (chance() < 0.01) p.ms += 300;  // (a pause now and then)
      p.lists = p.ms * s.lists;
      r.with += p.second, ++r.pictures, r.ms += p.ms, r.best += std::min(one, one * (1 - s.gain));
      t += p.ms, c.picture(p, t);
    }
    return r;
  };
  const Scene chase{4200, 90, 0.052, 0.15, 0.95, 0.12}, cell{1800, 80, 0.028, 0.0, 0.97, 0.3}, worse{2800, 80, 0.045, -0.06, 0.95, 0.12}, menu{88, 32, 0, 0, 0.5, 0.6}, light{3000, 100, 0.045, 0.05, 0.95, 0.15};
  uint32_t chase_wrong = 0, cell_wrong = 0, worse_wrong = 0, light_wrong = 0, menu_with = 0, late = 0, full_with = 0, full_late = 0, over_the_best = 0, needless = 0;
  for (int k = 0; k < 60; ++k) {
    {  // the thread is the wall: the second one is taken, soon, and kept
      Choice c;
      const Played first = play(c, chase, 14, 0.05), then = play(c, chase, 40, 0.05);
      late += c.answers[Choice::class_of(4200)].known ? 0 : 1, chase_wrong += then.with < then.pictures * 9 / 10;
      over_the_best += first.ms + then.ms > (first.best + then.best) * 1.05;
      play(c, menu, 10, 0.05), menu_with += play(c, menu, 5, 0.05).with;  // a menu: never
      chase_wrong += play(c, chase, 20, 0.05).with < 40;                    // and back: known at once
    }
    {  // few draws for some seconds between: nothing is asked for that
      Choice c;
      play(c, chase, 14, 0.05), play(c, menu, 4, 0.05);
      const uint32_t asked = c.asked;
      play(c, chase, 5, 0.05), needless += c.answers[Choice::class_of(4200)].known && c.asked != asked;
    }
    { Choice c; play(c, cell, 20, 0.05); const Played r = play(c, cell, 60, 0.05); cell_wrong += r.with > r.pictures / 3; }
    { Choice c; play(c, worse, 25, 0.05); const Played r = play(c, worse, 20, 0.05); worse_wrong += r.with > r.pictures / 4; }
    { Choice c; play(c, light, 40, 0.04); const Played r = play(c, light, 20, 0.04); light_wrong += r.with < r.pictures * 3 / 4; }
    {  // no hardware thread free: it is not even asked; while it is at work and no longer helps then, it is asked again and goes
      Choice c;
      Scene s = chase, m = menu;
      s.idle = m.idle = 0.005;
      play(c, m, 5, 0.05), full_with += play(c, s, 20, 0.05).with;
      Choice d;
      play(d, chase, 20, 0.05), s.gain = -0.05, play(d, s, 50, 0.05), full_late += d.answers[4].on || play(d, s, 10, 0.05).with > 25;
    }
  }
  check(!late && chase_wrong <= 1 && over_the_best <= 6, std::format("the second thread's choice: a scene it helps by 15 %: {} of 60 without an answer after 14 s, {} times not kept, {} times over 5 % slower than the best", late, chase_wrong, over_the_best));
  check(needless <= 3, std::format("the second thread's choice: a menu between, and it asked anew {} times of 60", needless));
  check(!menu_with, std::format("the second thread's choice: {} pictures of a menu had it", menu_with));
  check(cell_wrong <= 8 && worse_wrong <= 2, std::format("the second thread's choice: a scene it does not help: taken {} times of 60; one it slows down by 6 %: {}", cell_wrong, worse_wrong));
  check(light_wrong <= 12, std::format("the second thread's choice: a scene it helps by 5 %: missed {} times of 60", light_wrong));
  check(!full_with && full_late <= 6, std::format("the second thread's choice: no hardware thread free: {} pictures had it; {} times of 60 it stayed at work", full_with, full_late));
  {  // another scene with as many draws, where it does not help: found out before the answer's time is over
    Choice c;
    play(c, chase, 30, 0.03);
    const bool was = c.wants;
    Scene s = chase;
    s.fixed *= 1.7, s.each *= 1.7, s.gain = -0.1;
    play(c, s, 30, 0.03);
    check(was && !c.wants, std::format("the second thread's choice: another scene with as many draws: {} before, {} after", was ? "with it" : "without", c.wants ? "with it" : "without"));
    const std::string told = c.line();
    check(told.find("one thread") != std::string::npos && !c.said.empty() && c.line().starts_with("0 pictures with"), "the second thread's choice: what it says: " + told);
  }
  {  // what a measurement of its own slows down counts for neither side, and a picture without its thread does not count for it
    Choice c;
    play(c, chase, 1, 0.02);
    uint32_t left = 0;
    for (int k = 0; k < 200 && !c.answers[4].known; ++k) {
      Picture p;
      p.draws = 4200, p.second = c.wants, p.ms = p.second ? 260 : 305, p.lists = p.ms * 0.95, p.idle = 0.1;
      if (k % 3 == 1) p.counts = false, p.ms = p.second ? 900 : 100, ++left;
      if (k % 7 == 2 && c.wants) p.second = false, p.ms = 100;
      t += p.ms, c.picture(p, t);
    }
    check(left && c.answers[4].known && c.answers[4].on && std::abs(c.answers[4].gain - (1 - 260.0 / 305)) < 0.01, std::format("the second thread's choice: only its own pictures count: {:.3f} instead of {:.3f}", c.answers[4].gain, 1 - 260.0 / 305));
  }
}
