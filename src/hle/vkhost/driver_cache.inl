// driver_cache.inl (2026-12-26, memory and time): the instance is made without the driver's own cache of programs. Included by vkhost.cpp.
// Intel's driver keeps the programs it has compiled in one file for each NAME of a program file (gdkhost.exe, gdkcompat.exe) under AppData\LocalLow\Intel\ShaderCache, and vkCreateInstance reads
// the whole of it into the heap. On 2026-12-26 that was 509 MiB of private memory and 2.2 s at every start of the game (123 MB on the disk), and 845 MiB and 5 s at every start of gdkcompat.exe,
// which is every pipeline helper: one for each program of the offline compile. Nothing needs it: our programs come from the store and bring their copies along (T/agent24/room, the same 106
// of them: 1,980 MiB private with the driver's file, 1,137 without).
// The driver does without a file it cannot open. So this process has it open for reading, shared with readers only, from before the instance is made until it ends: the driver neither reads
// nor writes it. Nothing is deleted and no setting is changed, and the files of other programs are touched only by the search below.
// Which file it is only the driver knows, the name is a hash. If the instance took more than kMuch, the files that fit are tried, the newest first; one that makes the difference (with it held:
// little, without: much, with it: little) is remembered in <store>/driver-cache.txt. GDK_DRIVER_CACHE=1: the driver's own cache is read, as before.
namespace driver_cache {
constexpr uint64_t kMuch = 64ull << 20;
HANDLE g_held = INVALID_HANDLE_VALUE;
uint64_t private_bytes() {
  PROCESS_MEMORY_COUNTERS_EX m{sizeof m};
  return GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m) ? uint64_t(m.PrivateUsage) : 0;
}
std::filesystem::path folder() {
  PWSTR p = nullptr;
  std::filesystem::path f;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppDataLow, 0, nullptr, &p)) && p) f = std::filesystem::path(p) / L"Intel" / L"ShaderCache";
  CoTaskMemFree(p);
  return f;
}
std::string exe_name() {
  wchar_t w[1024] = {};
  GetModuleFileNameW(nullptr, w, 1023);
  std::string s;
  for (const wchar_t c : std::filesystem::path(w).filename().wstring()) s += c < 128 && c > 32 ? char(std::tolower(int(c))) : '_';
  return s;
}
std::filesystem::path note() { return store_root().empty() ? std::filesystem::path() : store_root() / "driver-cache.txt"; }
std::string remembered(const std::string& exe) {  // lines "<program file> <file in the driver's folder>"; the last one counts
  std::ifstream f(note());
  std::string a, b, found;
  while (f >> a >> b)
    if (a == exe && b.find_first_of("\\/:") == std::string::npos) found = b;
  return found;
}
void release() {
  if (g_held != INVALID_HANDLE_VALUE) CloseHandle(g_held), g_held = INVALID_HANDLE_VALUE;
}
bool hold(const std::filesystem::path& f) {
  release();
  for (int k = 0; k < 10; ++k) {
    g_held = CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_held != INVALID_HANDLE_VALUE) return true;
    if (GetLastError() != ERROR_SHARING_VIOLATION) return false;
    Sleep(20);  // (the driver in another process of this name)
  }
  return false;
}
VkResult create_instance(const VkInstanceCreateInfo& ic, VkInstance* out) {
  const char* v = std::getenv("GDK_DRIVER_CACHE");
  std::error_code ec;
  const std::filesystem::path dir = v && *v == '1' ? std::filesystem::path() : folder();
  if (dir.empty() || !std::filesystem::is_directory(dir, ec)) return vkCreateInstance(&ic, nullptr, out);
  uint64_t took = 0;
  double ms = 0;
  const auto make = [&] {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&a);
    const uint64_t before = private_bytes();
    const VkResult r = vkCreateInstance(&ic, nullptr, out);
    const uint64_t after = private_bytes();
    QueryPerformanceCounter(&b);
    took = after > before ? after - before : 0, ms = double(b.QuadPart - a.QuadPart) * 1000 / double(f.QuadPart);
    return r;
  };
  const std::string exe = exe_name(), known = remembered(exe);
  const bool held = !known.empty() && hold(dir / known);
  VkResult r = make();
  const auto little = [&] { return took < kMuch || ms < 300; };  // (much in a short time is no file that was unpacked, but other threads of this process)
  if (r == VK_SUCCESS && held && !little()) vkDestroyInstance(*out, nullptr), *out = VK_NULL_HANDLE, r = make();  // (they may take their time as well: once more)
  if (r != VK_SUCCESS) return r;
  if (little()) {
    if (held) log::info("vkhost: the driver starts without its own cache of programs ({} MiB on the disk; GDK_DRIVER_CACHE): {} MiB, {:.0f} ms", std::filesystem::file_size(dir / known, ec) >> 20, took >> 20, ms);
    return r;
  }
  struct File {
    std::filesystem::file_time_type written;
    std::filesystem::path path;
  };
  std::vector<File> files;
  for (const auto& e : std::filesystem::directory_iterator(dir, ec))
    if (const uint64_t n = e.file_size(ec); !ec && n > took / 20 && n < took && !(held && e.path().filename() == known)) files.push_back({e.last_write_time(ec), e.path()});
  std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.written > b.written; });
  if (files.size() > 8) files.resize(8);
  const uint64_t much = took;
  const double long_ms = ms;
  const auto again = [&](const std::filesystem::path* with) {  // whether the instance is made, and takes little
    vkDestroyInstance(*out, nullptr), *out = VK_NULL_HANDLE;
    release();
    if (with && !hold(*with)) with = nullptr;
    r = make();
    return r == VK_SUCCESS && with && (little() || took < much / 4);
  };
  for (const File& f : files) {
    if (!again(&f.path)) {
      if (r != VK_SUCCESS) return release(), r;
      continue;
    }
    again(nullptr);
    if (r != VK_SUCCESS) return r;
    if (little() || took < much / 2) continue;  // (it was not the file)
    if (!again(&f.path)) return r;
    if (std::ofstream o(note(), std::ios::app); o) o << exe << ' ' << f.path.filename().string() << '\n';
    log::info("vkhost: the driver read a cache of its own at the start, {} MiB of memory in {:.0f} ms: it is held shut from now on ({}; GDK_DRIVER_CACHE): {} MiB, {:.0f} ms", much >> 20, long_ms,
              f.path.filename().string(), took >> 20, ms);
    return r;
  }
  release();
  log::info("vkhost: the instance took {} MiB in {:.0f} ms, and none of {} files of the driver's own cache explains it", much >> 20, long_ms, files.size());
  return r;
}
}  // namespace driver_cache
