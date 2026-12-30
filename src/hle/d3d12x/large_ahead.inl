// large_ahead.inl (2026-12-27), part of replay.cpp, included by lean_exec.inl: the window of large programs at work (large_ahead.h), and what else a missing form cost the replaying thread.
LargeAhead g_large;                               // (g_lean_ready_lock)
struct LargeAsked {                               // (g_lean_ready_lock) the names of the large forms this run asks for, each once, for the next one
  std::unordered_set<std::wstring> told;
  std::vector<std::wstring> before;               // before the file was open
  std::FILE* to = nullptr;
} g_large_asked;
std::atomic<uint64_t> g_large_late_us{0};         // what the replaying thread took to make those that were not there
std::atomic<uint64_t> g_large_new_at{0};          // (2026-12-27) when one was asked for that this run had not asked for before
bool large_ahead_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_LARGE_AHEAD"); return !(v && *v == '0'); }();
  return on;
}
void large_asked(const std::wstring& name, bool had) {  // (g_lean_ready_lock) by the replaying thread
  if (!large_ahead_on()) return;
  g_large.ask(name, had);
  if (!g_large_asked.told.insert(name).second) return;
  g_large_new_at.store(GetTickCount64(), std::memory_order_relaxed);
  if (!g_large_asked.to) return void(g_large_asked.before.size() < 4096 ? g_large_asked.before.push_back(name) : void());
  const std::wstring line = name + L"\n";
  std::fwrite(line.data(), sizeof(wchar_t), line.size(), g_large_asked.to), std::fflush(g_large_asked.to);
}
// (2026-12-26, measured) Very large programs: left to itself the driver tries the wide forms first and ends at 8 lanes all the same. Pso 52753 (28,000 instructions): 344 s, 171,514 instructions and 14.5 KB
// of spill; asked for 8 lanes at once 187 s, 148,502 and 12.4 KB. One that the store has as the driver made it stays. GDK_LARGE_AT_8=0: all as the driver does. `keep`: the answer holds for the run.
uint32_t lean_large_width(const std::filesystem::path& index, const lifter::gfx10::LeanProgram& p, std::span<const uint32_t> spirv, bool keep) {
  namespace vc = vkhost::compute;
  static const bool at_8 = [] { const char* e = std::getenv("GDK_LARGE_AT_8"); return !(e && *e == '0'); }();
  static std::mutex m;
  static std::unordered_map<std::wstring, uint32_t> known;
  if (!at_8) return 0;
  if (keep) {
    HeldFirst first;  // (common/held_first.h)
    std::lock_guard g(m);
    if (const auto it = known.find(index.native()); it != known.end()) return it->second;
  }
  uint32_t width;
  {
    vc::PeekOnly peek;
    std::string no;
    vc::create(spirv, "main", lean_bindings(p), p.push_bytes, vc::kPlainSets, &no);
    width = vc::peeked() ? 0 : 8;
  }
  HeldFirst first;
  std::lock_guard g(m);
  if (keep) known[index.native()] = width;
  return width;
}
// (2026-12-27) A request for a form the store has not (save_lean_job) needs the program's whole plan, which is worked out for it once more, and 18 ms of the replaying thread: 41 times in the film's first
// pictures of exec380, the same ones in every run until they are compiled. Nobody waits for the file: a thread of its own writes it. GDK_JOBS_LATER=0: at once, as before.
struct JobWriter {
  std::mutex m;
  std::condition_variable more;
  std::deque<std::function<void()>> line;
  bool runs = false;
  std::atomic<uint64_t> written{0}, us{0};
  void give(std::function<void()> job) {
    std::lock_guard g(m);
    line.push_back(std::move(job));
    if (!std::exchange(runs, true))
      std::thread([this] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        for (;;) {
          std::function<void()> job;
          {
            HeldFirst first;
            std::unique_lock l(m);
            more.wait(l, [&] { return !line.empty(); });
            job = std::move(line.front()), line.pop_front();
          }
          const auto t0 = std::chrono::steady_clock::now();
          job();
          us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()), ++written;
        }
      }).detach();
    more.notify_one();
  }
};
JobWriter& job_writer() { static JobWriter& w = *new JobWriter; return w; }  // (never destroyed: its thread ends with the process)
