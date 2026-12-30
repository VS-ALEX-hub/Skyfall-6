// split_test.inl (2026-12-29), part of d3d12x.cpp behind replay_list, called by selftest-park: the line between the two threads (split.h) with made-up jobs, and whole draws (split_draws.inl) on one
// thread and on two (split_bench.inl).
void split_line_test(const std::function<void(bool, const std::string&)>& check) {
  // Jobs without a lock around what they touch: should two ever run at once, or one before its turn, the log below says so.
  struct Made {
    uint64_t number = 0;
    uint32_t work = 0, says = 0;  // says: what run answers at first
  };
  static struct Seen {
    std::vector<uint64_t> order;           // (whoever plays)
    std::vector<uint32_t> how;             // 0 played, else mended for that reason
    uint32_t inside = 0, beside = 0, wrong_thread = 0;
    DWORD giver = 0;
  } seen;
  using MadeLine = split_line::Line<Made, 16>;
  const auto spin = [](uint32_t n) { for (uint32_t k = 0; k < n; ++k) _mm_pause(); };
  static const auto busy = [](uint32_t n) { for (uint32_t k = 0; k < n; ++k) _mm_pause(); };
  const auto run = [](Made& m) -> int {
    if (seen.inside++) ++seen.beside;
    busy(m.work);
    if (!m.says) seen.order.push_back(m.number), seen.how.push_back(0);
    --seen.inside;
    return int(m.says);
  };
  const auto mend = [](Made& m, int how) {
    if (seen.inside++) ++seen.beside;
    seen.wrong_thread += GetCurrentThreadId() != seen.giver || uint32_t(how) != m.says;
    busy(m.work);
    seen.order.push_back(m.number), seen.how.push_back(uint32_t(how));
    --seen.inside;
  };
  uint64_t x = 0x9E3779B97F4A7C15ull;
  const auto next = [&](uint32_t n) { x ^= x << 13, x ^= x >> 7, x ^= x << 17; return uint32_t(x >> 33) % n; };
  seen = {}, seen.giver = GetCurrentThreadId();
  uint64_t given = 0, wrong = 0, early = 0, by_second = 0, by_giver = 0, mended = 0, full = 0;
  std::vector<uint32_t> says;
  constexpr int kRounds = 1500;
  for (int way = 0; way < 3; ++way) {  // 0: with the second thread; 1: with one that comes late; 2: with none at all
    MadeLine line(run, mend);
    std::jthread second;
    const auto start = [&] { second = std::jthread([&line] { line.serve(); }); };
    if (way == 0) start();
    for (int round = 0; round < kRounds; ++round) {
      if (way == 1 && round == kRounds / 2) start();
      const uint32_t jobs = way == 2 ? next(15) : 1 + next(next(4) ? 8 : 60), pace = next(4) * next(200), size = next(3) * next(300), trouble = next(5) ? 0 : 1 + next(6);
      for (uint32_t k = 0; k < jobs; ++k) {
        if (way == 1 && !second.joinable() && line.waiting() == 16) line.finish();  // (nobody makes room but the giver)
        Made& m = line.place();
        m.number = given++, m.work = size ? next(size) : 0, m.says = trouble && !next(trouble) ? 1 + next(3) : 0;
        says.push_back(m.says);
        line.give();
        if (pace) spin(next(pace));
        if (!next(200)) Sleep(1);  // (it falls asleep)
      }
      line.finish();
      early += seen.order.size() != given;
    }
    by_second += line.tally.second, by_giver += line.tally.giver, mended += line.tally.mended, full += line.full;
    line.finish(), line.end();
  }
  for (size_t k = 0; k < seen.order.size(); ++k) wrong += seen.order[k] != k || (k < says.size() && seen.how[k] != says[k]);
  check(seen.order.size() == given && !wrong, std::format("the line of two threads: {} jobs of {}, {} out of their turn or otherwise than they said", seen.order.size(), given, wrong));
  check(!early, std::format("the line of two threads: behind finish() {} times not all had been played", early));
  check(!seen.beside && !seen.wrong_thread, std::format("the line of two threads: {} jobs beside another one, {} mended by another thread than the giver, or for another reason", seen.beside, seen.wrong_thread));
  check(by_second > given / 20 && by_giver > given / 20 && mended > given / 200 && full > 0, std::format("the line of two threads: {} jobs by the second thread, {} by the giver, {} mended, {} times full", by_second, by_giver, mended, full));
  std::printf("  two threads, %llu jobs in %d runs: %llu by the second, %llu by the giver, %llu mended; %llu times full\n", (unsigned long long)given, 3 * kRounds, (unsigned long long)by_second, (unsigned long long)by_giver,
              (unsigned long long)mended, (unsigned long long)full);
}
#include "hle/d3d12x/split_bench.inl"
#include "hle/d3d12x/split_choice_test.inl"
void split_test(const std::function<void(bool, const std::string&)>& check) {
  check(split::way_said(nullptr, nullptr) == 0 && split::way_said("", "1") == 3 && split::way_said(nullptr, "1") == 3 && split::way_said("0", "1") == 0 && split::way_said("1", "1") == 1 && split::way_said("2", nullptr) == 2 && split::way_said("3", "0") == 3 &&
            split::way_said(nullptr, "0") == 0, "GDK_SPLIT: off by itself, chosen by what it brings with GDK_PLAY_MODE=1, its own value goes first");
  split_choice_test(check);
  split_line_test(check);
  split_bench(check);
}
