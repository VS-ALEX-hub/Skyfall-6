// M5 (first light): host window + Vulkan swapchain. See present.h.
#define VK_USE_PLATFORM_WIN32_KHR
#include <string>
#include <algorithm>
#include <fstream>
#include <filesystem>
#include <array>
#include <windows.h>
#include <psapi.h>
#include <dwmapi.h>
#include <vulkan/vulkan.h>

#include "hle/vkhost/present.h"
#include "hle/vkhost/info_card.h"

#include "common/log.h"
#include "common/store_root.h"
#include "hle/vkhost/fault.h"
#include "hle/vkhost/chip_table.h"
#include "hle/vkhost/intro.h"
#include "hle/vkhost/recorder.h"
#include "hle/vkhost/vkhost.h"
#include "hle/vkhost/compute.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <condition_variable>
#include <cmath>
#include <format>
#include <mutex>
#include <optional>
#include <utility>
#include <thread>
#include <vector>
// (2026-12-14, speed) Environment switches never change after start-up (nothing in the runtime sets them), so each
// call site reads its variable once: std::getenv takes the CRT lock and scans the whole environment, and the
// per-draw / per-slot / per-dispatch checks cost ~10% of the submit thread in the story.
#ifndef GDK_ENV
#define GDK_ENV(name) ([]() -> const char* { static const char* const gdk_env_value = std::getenv(name); return gdk_env_value; }())
#endif

namespace gdk::hle::vkhost::present {
namespace {

constexpr uint32_t kWidth = 1280, kHeight = 720;  // the legacy window's client area (16:9, a quarter of 2160p by area)
// GDK_PRESENT_SIZE (M23): "1080p" (default) presents a 1920x1080 back buffer: the window is made
// per-monitor DPI aware (so its client area is in physical pixels; Windows display scaling would
// otherwise shrink it) and is borderless at the monitor's origin when the monitor is not larger
// than 1920x1080 (a framed window could not have a 1920x1080 client area there), framed otherwise.
// "legacy" restores the M22 presentation: a 1280x720 framed window, one bilinear blit.
bool present_legacy() {
  static const bool legacy = [] {
    const char* strict = GDK_ENV("GDK_STRICT_1080P");
    if (strict && strict[0] == '1' && strict[1] == '\0') return false;
    const char* v = GDK_ENV("GDK_PRESENT_SIZE");
    return v && (std::string(v) == "legacy" || std::string(v) == "720p");
  }();
  return legacy;
}
uint32_t client_width() { return present_legacy() ? kWidth : 1920u; }
uint32_t client_height() { return present_legacy() ? kHeight : 1080u; }

struct State {
  std::mutex lock;
  HWND window = nullptr;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkExtent2D extent{};
  std::vector<VkImage> images;
  VkCommandPool pool = VK_NULL_HANDLE;
  // Two in-flight sets (M25: GDK_PRESENT_ASYNC): a present's command buffer, semaphores, fence and
  // FPS-overlay buffer are reused only after the present two frames earlier has completed.
  struct Flight {
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE, rendered = VK_NULL_HANDLE;
    VkFence done = VK_NULL_HANDLE;
    bool pending = false;
    std::atomic<bool> sent{false};  // its submission has reached the queue: `done` will be signalled
    compute::Buffer overlay;
  };
  uint64_t last_item = 0;  // (recorder::presents_in_line) the last present's number in the recorder's line
  Flight flight[2];
  uint32_t next_flight = 0;
  bool failed = false;
  bool own_picture = true;  // the picture shown last was the title's own, not a DIAGNOSTIC one
  std::atomic<uint64_t> frames{0};
  // FPS overlay (top left): presented frames per second over ~0.5 s windows, drawn into a small
  // host-visible BGRA buffer (one per in-flight set) and copied into the swapchain image after the blit.
  std::chrono::steady_clock::time_point window_start{};
  uint32_t window_frames = 0;
  double fps = 0;
  // Present intervals (ms) since the last report: logged every 64 presents (every 16 presents: mean, median, p95,
  // max, and intervals longer than twice the median: a dropped-frame proxy).
  std::chrono::steady_clock::time_point last_present{};
  std::vector<double> intervals;
  // 2026-12-08: the overlay's frame-time graph (the last kGraphBars present intervals, ms).
  std::array<float, 96> history{};
  uint32_t history_next = 0, history_count = 0;
  // 2026-12-08 (evening): the session card's statistics: every present interval since the start (for
  // the average) and the last 1000 (for the 1% low).
  std::chrono::steady_clock::time_point session_start{};
  uint64_t session_frames = 0;
  std::array<float, 1000> recent{};
  uint32_t recent_next = 0, recent_count = 0;
};
// The info strip along the top edge (info_card.h draws it; 2026-12-28: a strip in the look of the intro, before a card at the top left). Here: its figures, and the copy into each frame.
//   Previous run: current-run.txt in store_root() is rewritten every 5 s with this run's elapsed
//   seconds; at start the previous content becomes the "last run" (so a crashed run is counted too).
//   Update note and header artwork: update-notes.txt and skyfall-banner.bmp beside gdkrun.dll (copied from config/ by the build).
// The card is re-rendered ten times a second into a cached BGRA image, copied into each frame's buffer.
constexpr uint32_t kOverlayW = kCardW, kOverlayH = kCardH, kGraphBars = kCardBars;

std::filesystem::path session_dir() { return store_root(); }
// The previous run's elapsed seconds (read once, before this run overwrites it), or -1.
double last_run_seconds() {
  static const double v = [] {
    std::error_code ec;
    const auto dir = session_dir();
    std::filesystem::create_directories(dir, ec);
    std::ifstream f(dir / L"current-run.txt");
    double s = -1;
    if (f) f >> s;
    return s;
  }();
  return v;
}
void save_run_seconds(double s) {
  const auto dir = session_dir();
  if (dir.empty()) return;
  std::ofstream f(dir / L"current-run.txt", std::ios::trunc);
  if (f) f << std::format("{:.0f}", s);
}
std::filesystem::path module_dir() {  // gdkrun.dll's folder
  HMODULE self = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&module_dir), &self);
  wchar_t path[MAX_PATH] = {};
  GetModuleFileNameW(self, path, MAX_PATH);
  return std::filesystem::path(path).parent_path();
}
std::wstring update_notes() {
  static const std::wstring v = [] {
    std::ifstream f(module_dir() / L"update-notes.txt");
    std::string line, all;
    while (f && std::getline(f, line)) {
      if (line.empty() || line[0] == '#') continue;
      all = line;  // the first non-comment line
      break;
    }
    if (const char* u = std::getenv("GDK_UPSCALER"); u && std::string_view(u) == "light") all = "Own light upscaler (test switch). " + all;  // (2026-12-24) not the title's picture
    if (all.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, all.data(), int(all.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, all.data(), int(all.size()), w.data(), n);
    return w;
  }();
  return v;
}
struct Card {
  std::vector<uint8_t> image;  // the last render, BGRA, alpha 255
  std::chrono::steady_clock::time_point rendered{};
  bool ready = false;
  // (2026-12-24, speed) Drawn on a thread of its own (3 ms on the thread that feeds the GPU, in every frame of the story): the frame shows the last one finished.
  std::mutex lock;             // the three below
  std::condition_variable wake;
  std::vector<uint8_t> next;   // a finished render, not taken yet
  std::optional<CardData> ask;
  bool working = false, started = false;
};
Card& card() {
  static Card c;
  return c;
}
void render_card(const State& s, double fps) {
  Card& c = card();
  const auto now = std::chrono::steady_clock::now();
  CardData d;
  d.fps = fps;
  d.session_seconds = s.session_start.time_since_epoch().count() ? std::chrono::duration<double>(now - s.session_start).count() : 0;
  d.average = d.session_seconds > 0 ? double(s.session_frames) / d.session_seconds : 0;
  if (s.recent_count >= 20) {
    std::vector<float> v(s.recent.begin(), s.recent.begin() + s.recent_count);
    std::sort(v.begin(), v.end());
    const float p99 = v[std::min<size_t>(v.size() - 1, v.size() * 99 / 100)];
    d.low = p99 > 0 ? 1000.0 / p99 : 0;
  }
  PROCESS_MEMORY_COUNTERS_EX pm{};
  pm.cb = sizeof pm;
  if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm)) d.ram_gb = double(pm.PrivateUsage) / double(1ull << 30);
  static const double cap = [] {  // the limit the launcher's job object really sets
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    if (!QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &li, sizeof li, nullptr)) return 0.0;
    const DWORD f = li.BasicLimitInformation.LimitFlags;
    const uint64_t b = f & JOB_OBJECT_LIMIT_PROCESS_MEMORY ? li.ProcessMemoryLimit : f & JOB_OBJECT_LIMIT_JOB_MEMORY ? li.JobMemoryLimit : 0;
    return double(b) / double(1ull << 30);
  }();
  d.ram_cap_gb = cap;
  d.frames = std::min(s.history_count, kCardBars);
  for (uint32_t i = 0; i < d.frames; ++i) d.frame_ms[kCardBars - d.frames + i] = s.history[(s.history_next + kGraphBars - s.history_count + i) % kGraphBars];
  d.last_run_seconds = last_run_seconds();
  d.note = update_notes();
  d.flat = flat_view();
  static const bool low = [] { const char* v = std::getenv("GDK_PLAY_MODE"); return v && *v == '1'; }();
  d.low_graphics = low;
  d.inside = g_inside_height.load(std::memory_order_relaxed);
  {  // the laptop itself, once a second
    static std::chrono::steady_clock::time_point read{};
    static uint64_t idle_before = 0, all_before = 0;
    static double cpu = -1, free_gb = -1;
    static int battery = -1;
    static bool plugged = false;
    if (now - read >= std::chrono::seconds(1)) {
      read = now;
      FILETIME idle{}, kernel{}, user{};
      const auto ticks = [](const FILETIME& t) { return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
      if (GetSystemTimes(&idle, &kernel, &user)) {  // the kernel's time holds the idle time
        const uint64_t i = ticks(idle), all = ticks(kernel) + ticks(user);
        if (all_before && all > all_before) cpu = 100.0 * (1.0 - double(i - idle_before) / double(all - all_before));
        idle_before = i, all_before = all;
      }
      MEMORYSTATUSEX m{};
      m.dwLength = sizeof m;
      if (GlobalMemoryStatusEx(&m)) free_gb = double(m.ullAvailPhys) / double(1ull << 30);
      SYSTEM_POWER_STATUS p{};
      if (GetSystemPowerStatus(&p)) battery = p.BatteryLifePercent <= 100 ? int(p.BatteryLifePercent) : -1, plugged = p.ACLineStatus == 1;
    }
    d.cpu = cpu, d.free_gb = free_gb, d.battery = battery, d.plugged = plugged;
  }
  static const std::wstring banner = (module_dir() / L"skyfall-banner.bmp").wstring();
  d.banner_path = banner;
  c.rendered = now;
  if (!c.ready) {  // the first one is waited for
    c.ready = render_info_card(d, c.image);
    return;
  }
  std::lock_guard g(c.lock);
  c.ask = std::move(d);
  if (!std::exchange(c.started, true))
    std::thread([] {
      Card& c = card();
      std::vector<uint8_t> image;
      for (std::unique_lock g(c.lock);;) {
        c.wake.wait(g, [&] { return c.ask.has_value(); });
        const CardData d = *std::exchange(c.ask, std::nullopt);
        c.working = true;
        g.unlock();
        const bool ok = render_info_card(d, image);
        g.lock();
        c.working = false;
        if (ok) c.next.swap(image);
      }
    }).detach();
  c.wake.notify_one();
}
void draw_overlay(compute::Buffer& overlay, const State& s) {
  if (!overlay.map) overlay = compute::make_buffer(kOverlayW * kOverlayH * 4);
  if (!overlay.map) return;
  Card& c = card();
  const auto now = std::chrono::steady_clock::now();
  bool busy = false;
  if (std::lock_guard g(c.lock); true) {
    busy = c.working || c.ask.has_value();
    if (!c.next.empty()) c.image.swap(c.next), c.next.clear();
  }
  if (!c.ready || (!busy && now - c.rendered >= std::chrono::milliseconds(100))) render_card(s, s.fps);  // 100 ms: the RAM figure live
  if (c.ready) std::memcpy(overlay.map, c.image.data(), c.image.size());
  static auto saved = now;
  if (now - saved >= std::chrono::seconds(5) && s.session_start.time_since_epoch().count()) {
    saved = now;
    save_run_seconds(std::chrono::duration<double>(now - s.session_start).count());
  }
}
State& state() {
  static State s;
  return s;
}

std::atomic<int> g_capture_requests{0};
std::atomic<bool> g_flat_view{[] { const char* v = std::getenv("GDK_VIEW"); return v && std::string_view(v) == "flat"; }()};
bool keeps_screen() { static const bool on = [] { const char* v = std::getenv("GDK_KEEP_SCREEN"); return !(v && *v == '0'); }(); return on; }
LRESULT CALLBACK window_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
  // (2026-12-27) Closing the window did nothing. The player then took the Task Manager, and that and the game stood still for 16 seconds. Whoever closes the window (Alt+F4, its X, "End task") wants the game to
  // end: at once, as if it were switched off; the title's own saves are on the disk by then. GDK_CLOSE_ENDS=0: nothing happens, as before.
  if (m == WM_CLOSE) {
    static const bool ends = [] { const char* v = std::getenv("GDK_CLOSE_ENDS"); return !(v && *v == '0'); }();
    if (!ends) return 0;
    log::info("present: the window was closed: the game ends");
    log::flush();
    ShowWindow(w, SW_HIDE);
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
  }
  // (2026-12-27) No screen saver over the game: Windows does not count a controller as somebody being there. After 12 minutes the laptop's own one (OLED Care) ran beside the game and took 20 to 35 %
  // of the chip's speed (exec375, exec378). Only while this window lives; no setting of Windows is changed. GDK_KEEP_SCREEN=0: as before.
  if (m == WM_SYSCOMMAND && ((wp & 0xFFF0) == SC_SCREENSAVE || (wp & 0xFFF0) == SC_MONITORPOWER) && keeps_screen()) return 0;
  if (m == WM_KEYDOWN && wp == VK_F12 && !(lp & (1 << 30))) ++g_capture_requests;  // frame capture (not auto-repeat)
  if (m == WM_KEYDOWN && wp == VK_F9 && !(lp & (1 << 30))) {  // the flat-colour view on or off
    const bool on = !g_flat_view.load();
    g_flat_view = on;
    log::info("present: F9: {}", on ? "flat colours, without light" : "the finished picture");
  }
  return DefWindowProcW(w, m, wp, lp);
}

// The window lives on its own thread with a message loop (the title's threads pump no messages).
HWND create_window() {
  std::mutex m;
  std::condition_variable cv;
  HWND result = nullptr;
  bool ready = false;
  std::thread([&] {
    if (keeps_screen()) {  // (the request belongs to this process and goes with it)
      SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
      static wchar_t why[] = L"SKYFALL is running";
      REASON_CONTEXT rc{};
      rc.Version = POWER_REQUEST_CONTEXT_VERSION, rc.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING, rc.Reason.SimpleReasonString = why;
      const HANDLE request = PowerCreateRequest(&rc);
      const bool kept = request != INVALID_HANDLE_VALUE && PowerSetRequest(request, PowerRequestDisplayRequired);
      log::info("present: the screen stays on while the game runs, no screen saver ({})", kept ? "asked of Windows" : "only by the window");
    }
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = &window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"gdkcompat-present";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    // (2026-12-29) the task bar shows our own mark; the name there is "SKYFALL" (until then it told the number of the picture and its surface)
    const std::wstring mark = (module_dir() / L"skyfall.ico").wstring();
    const auto icon = [&](int across, int down) { return HICON(LoadImageW(nullptr, mark.c_str(), IMAGE_ICON, GetSystemMetrics(across), GetSystemMetrics(down), LR_LOADFROMFILE)); };
    wc.hIcon = icon(SM_CXICON, SM_CYICON), wc.hIconSm = icon(SM_CXSMICON, SM_CYSMICON);
    if (!wc.hIcon) log::warn("present: no icon at skyfall.ico beside gdkrun.dll ({})", GetLastError());
    RegisterClassExW(&wc);
    HWND w = nullptr;
    if (present_legacy()) {
      RECT r{0, 0, LONG(kWidth), LONG(kHeight)};
      AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
      w = CreateWindowExW(0, wc.lpszClassName, L"SKYFALL", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                          r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    } else {
      SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // client sizes in physical pixels
      const uint32_t cw = client_width(), ch = client_height();
      MONITORINFO mi{sizeof mi};
      GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
      const LONG mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
      if (mw <= LONG(cw) || mh <= LONG(ch)) {  // borderless at the monitor's origin
        w = CreateWindowExW(0, wc.lpszClassName, L"SKYFALL", WS_POPUP | WS_VISIBLE, mi.rcMonitor.left, mi.rcMonitor.top, LONG(cw), LONG(ch),
                            nullptr, nullptr, wc.hInstance, nullptr);
      } else {
        RECT r{0, 0, LONG(cw), LONG(ch)};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem());
        w = CreateWindowExW(0, wc.lpszClassName, L"SKYFALL", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                            r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
      }
      log::info("present: monitor {}x{} (physical), window {} for a {}x{} client area", mw, mh, mw <= LONG(cw) || mh <= LONG(ch) ? "borderless" : "framed",
                cw, ch);
    }
    {
      std::lock_guard g(m);
      result = w, ready = true;
    }
    cv.notify_one();
    if (!w) return;
    // One launch-time activation only. Do not keep stealing focus if the operator switches apps.
    ShowWindow(w, SW_RESTORE);
    BringWindowToTop(w);
    const BOOL activation_requested = SetForegroundWindow(w);
    RECT wr{};
    const BOOL rect_ok = GetWindowRect(w, &wr);
    const LONG vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const LONG vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    const bool intersects_desktop = rect_ok && wr.right > vx && wr.bottom > vy && wr.left < vx + vw && wr.top < vy + vh;
    DWORD window_pid = 0, window_session = DWORD(-1), process_session = DWORD(-1);
    GetWindowThreadProcessId(w, &window_pid);
    if (window_pid) ProcessIdToSessionId(window_pid, &window_session);
    ProcessIdToSessionId(GetCurrentProcessId(), &process_session);
    const DWORD active_console_session = WTSGetActiveConsoleSessionId();
    DWORD cloaked = 0;
    const HRESULT cloak_hr = DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    const HWND foreground = GetForegroundWindow();
    log::info("present: desktop-window hwnd=0x{:x}, is_window={}, visible={}, minimized={}, rect=({},{}-{},{}), desktop_intersection={}, "
              "window_pid={}, window_session={}, process_session={}, active_console_session={}, foreground={}, activation_requested={}, "
              "dwm_cloak_hr=0x{:08x}, cloaked={}",
              reinterpret_cast<uintptr_t>(w), IsWindow(w) != FALSE, IsWindowVisible(w) != FALSE, IsIconic(w) != FALSE, wr.left, wr.top, wr.right, wr.bottom,
              intersects_desktop, window_pid, window_session, process_session, active_console_session, foreground == w, activation_requested != FALSE,
              uint32_t(cloak_hr), cloak_hr == S_OK ? cloaked : DWORD(-1));
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }).detach();
  std::unique_lock g(m);
  cv.wait(g, [&] { return ready; });
  return result;
}

bool setup(State& s, std::string* error) {
  auto fail = [&](std::string why) {
    s.failed = true;
    if (error) *error = std::move(why);
    log::error("present: {}", *error);
    return false;
  };
  if (!info().swapchain) return fail("the Vulkan host has no swapchain / win32 surface extensions");
  // M23: the whole process per-monitor DPI aware (the swapchain's extent is queried on this thread, not
  // the window's), so a 1920x1080 client area is 1920x1080 physical pixels under display scaling.
  if (!present_legacy() && !SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
    log::warn("present: SetProcessDpiAwarenessContext failed ({}); display scaling may shrink the back buffer", GetLastError());
  s.window = create_window();
  if (!s.window) return fail(std::format("CreateWindowExW failed ({})", GetLastError()));
  VkWin32SurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
  si.hinstance = GetModuleHandleW(nullptr), si.hwnd = s.window;
  if (VkResult r = vkCreateWin32SurfaceKHR(instance(), &si, nullptr, &s.surface); r != VK_SUCCESS)
    return fail(std::format("vkCreateWin32SurfaceKHR ({})", int(r)));
  VkBool32 supported = VK_FALSE;
  vkGetPhysicalDeviceSurfaceSupportKHR(physical(), queue_family(), s.surface, &supported);
  if (!supported) return fail("the host queue cannot present to the window");
  VkSurfaceCapabilitiesKHR caps{};
  vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical(), s.surface, &caps);
  uint32_t n = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(physical(), s.surface, &n, nullptr);
  std::vector<VkSurfaceFormatKHR> formats(n);
  vkGetPhysicalDeviceSurfaceFormatsKHR(physical(), s.surface, &n, formats.data());
  VkSurfaceFormatKHR chosen = formats.empty() ? VkSurfaceFormatKHR{} : formats[0];
  for (const auto& f : formats)
    if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) chosen = f;
  if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return fail("swapchain images cannot be blit targets");
  s.extent = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : VkExtent2D{client_width(), client_height()};
  if (!present_legacy() && (s.extent.width != client_width() || s.extent.height != client_height()))
    log::warn("present: the window's client area is {}x{}, not {}x{} (the back buffer follows the window)", s.extent.width, s.extent.height,
              client_width(), client_height());
  VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  sc.surface = s.surface;
  sc.minImageCount = std::max(2u, caps.minImageCount);
  if (caps.maxImageCount) sc.minImageCount = std::min(sc.minImageCount, caps.maxImageCount);
  sc.imageFormat = chosen.format, sc.imageColorSpace = chosen.colorSpace, sc.imageExtent = s.extent, sc.imageArrayLayers = 1;
  sc.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  sc.preTransform = caps.currentTransform, sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  // Present mode: IMMEDIATE by default (GDK_PRESENT_MODE=fifo|mailbox|immediate). Measured
  // 2026-12-01: with FIFO the title's queue Signal, which drains the shared queue, waited ~17 ms
  // per call on this debug window's vsync-throttled presents (frame 112 -> 72 ms with IMMEDIATE,
  // presented title surfaces byte-identical). Falls back to FIFO when the surface lacks the mode.
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  const char* want = GDK_ENV("GDK_PRESENT_MODE");
  if (!want) want = "immediate";
  {
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical(), s.surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical(), s.surface, &n, modes.data());
    const VkPresentModeKHR wanted = std::string(want) == "immediate" ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                    : std::string(want) == "mailbox" ? VK_PRESENT_MODE_MAILBOX_KHR
                                                                     : VK_PRESENT_MODE_FIFO_KHR;
    if (std::find(modes.begin(), modes.end(), wanted) != modes.end()) mode = wanted;
  }
  sc.presentMode = mode, sc.clipped = VK_TRUE;
  // 2026-12-08: never exclusive fullscreen. The borderless window covers the monitor, which drivers may
  // otherwise promote to exclusive mode, so alt-tab waits for a display mode switch; DISALLOWED keeps it a
  // composed window (GDK_FULLSCREEN_EXCLUSIVE=1 leaves the driver's default).
  VkSurfaceFullScreenExclusiveInfoEXT fse{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT};
  fse.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
  const char* fse_env = GDK_ENV("GDK_FULLSCREEN_EXCLUSIVE");
  const bool disallow = !(fse_env && *fse_env == '1');
  if (disallow && vkhost::info().full_screen_exclusive) fse.pNext = const_cast<void*>(sc.pNext), sc.pNext = &fse;
  log::info("present: exclusive fullscreen {}", !disallow ? "left to the driver (GDK_FULLSCREEN_EXCLUSIVE=1)"
                                                : vkhost::info().full_screen_exclusive ? "disallowed (VK_EXT_full_screen_exclusive)"
                                                                                       : "cannot be disallowed: the driver lacks VK_EXT_full_screen_exclusive");
  if (VkResult r = vkCreateSwapchainKHR(device(), &sc, nullptr, &s.swapchain); r != VK_SUCCESS)
    return fail(std::format("vkCreateSwapchainKHR ({})", int(r)));
  s.format = chosen.format;
  vkGetSwapchainImagesKHR(device(), s.swapchain, &n, nullptr);
  s.images.resize(n);
  vkGetSwapchainImagesKHR(device(), s.swapchain, &n, s.images.data());
  VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, cp.queueFamilyIndex = queue_family();
  VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (vkCreateCommandPool(device(), &cp, nullptr, &s.pool) != VK_SUCCESS) return fail("command pool");
  for (auto& f : s.flight)
    if (vkCreateSemaphore(device(), &sem, nullptr, &f.acquired) != VK_SUCCESS || vkCreateSemaphore(device(), &sem, nullptr, &f.rendered) != VK_SUCCESS ||
        vkCreateFence(device(), &fc, nullptr, &f.done) != VK_SUCCESS)
      return fail("semaphores / fences");
  log::info("present: window {}x{}, swapchain {} images of format {}, {}", s.extent.width, s.extent.height, s.images.size(), int(s.format),
            mode == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX" : mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "IMMEDIATE" : "FIFO");
  return true;
}

void barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = src, b.dstAccessMask = dst, b.oldLayout = from, b.newLayout = to;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image, b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

}  // namespace

bool async_present() {
  static const bool on = [] {
    const char* v = GDK_ENV("GDK_PRESENT_ASYNC");
    return v && std::string(v) == "1";
  }();
  return on;
}
void wait_idle() {
  State& s = state();
  std::lock_guard g(s.lock);
  recorder::reach(std::exchange(s.last_item, 0), recorder::Why::present);
  for (auto& f : s.flight)
    if (f.pending) {
      if (f.sent.load(std::memory_order_acquire)) fault::wait_fences(device(), 1, &f.done, VK_TRUE, UINT64_MAX);
      vkFreeCommandBuffers(device(), s.pool, 1, &f.cb);
      f.cb = VK_NULL_HANDLE, f.pending = false;
    }
}
bool show(const compute::Image& source, const std::string& caption, std::string* error, bool may_defer) {
  State& s = state();
  std::lock_guard g(s.lock);
  if (s.failed) {
    if (error) *error = "presentation failed earlier";
    return false;
  }
  if (!s.swapchain && !setup(s, error)) return false;
  if (!source.image || source.kind != 0) {
    if (error) *error = "no 2D source image";
    return false;
  }
  // (2026-12-29) what the picture is (the title's own, or a DIAGNOSTIC one) goes into the log when it changes, no longer into the window's name
  const std::string_view kind = std::string_view(caption).substr(std::min(caption.size(), caption.find(" - ")));
  if (const bool own = caption.find("DIAGNOSTIC") == caption.npos; own != std::exchange(s.own_picture, own)) log::info("present: {}", own ? "the title's own picture again" : kind);
  recorder::reach(std::exchange(s.last_item, 0), recorder::Why::present);  // (the swapchain takes one thread at a time; a picture ago, so it is long over)
  // The in-flight set: wait for its previous present (two frames ago) before reusing anything of it.
  State::Flight& fl = s.flight[s.next_flight];
  s.next_flight = (s.next_flight + 1) % 2;
  if (fl.pending) {
    if (fl.sent.load(std::memory_order_acquire)) fault::wait_fences(device(), 1, &fl.done, VK_TRUE, UINT64_MAX);
    vkFreeCommandBuffers(device(), s.pool, 1, &fl.cb);
    fl.cb = VK_NULL_HANDLE, fl.pending = false;
  }
  uint32_t index = 0;
  if (VkResult r = vkAcquireNextImageKHR(device(), s.swapchain, 1000000000ull, fl.acquired, VK_NULL_HANDLE, &index); r != VK_SUCCESS &&
                                                                                                                   r != VK_SUBOPTIMAL_KHR) {
    if (error) *error = std::format("vkAcquireNextImageKHR ({})", int(r));
    return false;
  }
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = s.pool, ca.commandBufferCount = 1;
  VkCommandBuffer cb;
  vkAllocateCommandBuffers(device(), &ca, &cb);
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bb);
  const VkImage dst = s.images[index];
  barrier(cb, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
  barrier(cb, source.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  VkImageBlit blit{};
  blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  blit.srcOffsets[1] = {int32_t(source.width), int32_t(source.height), 1};
  blit.dstOffsets[1] = {int32_t(s.extent.width), int32_t(s.extent.height), 1};
  VkFilter filter = VK_FILTER_LINEAR;
  if (!present_legacy()) {
    if (source.width == s.extent.width && source.height == s.extent.height) {
      filter = VK_FILTER_NEAREST;  // same size: an exact copy (the replay already scaled it)
    } else {
      // Aspect ratio kept: the largest centred rectangle of the source's aspect; the rest black.
      const double sa = double(source.width) / source.height, da = double(s.extent.width) / s.extent.height;
      int32_t w = int32_t(s.extent.width), h = int32_t(s.extent.height);
      if (sa > da) h = int32_t(std::lround(w / sa));
      else w = int32_t(std::lround(h * sa));
      const int32_t x0 = (int32_t(s.extent.width) - w) / 2, y0 = (int32_t(s.extent.height) - h) / 2;
      blit.dstOffsets[0] = {x0, y0, 0}, blit.dstOffsets[1] = {x0 + w, y0 + h, 1};
      if (w != int32_t(s.extent.width) || h != int32_t(s.extent.height)) {
        const VkClearColorValue black{};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
        VkMemoryBarrier cm{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        cm.srcAccessMask = cm.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &cm, 0, nullptr, 0, nullptr);
      }
    }
  }
  vkCmdBlitImage(cb, source.image, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);
  {  // FPS overlay, top left
    const auto now = std::chrono::steady_clock::now();
    if (s.window_start.time_since_epoch().count() == 0) s.window_start = now;
    ++s.window_frames;
    const double dt = std::chrono::duration<double>(now - s.window_start).count();
    if (dt >= 0.5) s.fps = s.window_frames / dt, s.window_frames = 0, s.window_start = now;
    static uint32_t slowed = 0;  // (this thread's) since the last line
    if (chip_table::slowed()) ++slowed;
    else if (s.last_present.time_since_epoch().count() != 0)  // (2026-12-29) pictures whose dispatches go one by one to be timed, and those that waited behind them, are no measure (GDK_CHIP_TABLE)
      s.intervals.push_back(std::chrono::duration<double, std::milli>(now - s.last_present).count());
    s.last_present = now;
    if (s.intervals.size() >= 16) {
      std::vector<double> v = s.intervals;
      std::sort(v.begin(), v.end());
      double sum = 0;
      for (double x : v) sum += x;
      const double med = v[v.size() / 2];
      size_t slow = 0;
      for (double x : v) slow += x > 2 * med;
      log::info("present: {} intervals: mean {:.1f} ms ({:.1f} FPS), median {:.1f}, p95 {:.1f}, max {:.1f}; {} longer than twice the median{}", v.size(),
                sum / v.size(), 1000.0 * v.size() / sum, med, v[v.size() * 95 / 100], v.back(), slow, slowed ? std::format("; {} more are not in it, which GDK_CHIP_TABLE slowed down", slowed) : std::string());
      slowed = 0;
      s.intervals.clear();
    }
    if (s.session_start.time_since_epoch().count() == 0) {
      s.session_start = now;
      last_run_seconds();  // read the previous run before this one is saved over it
    }
    ++s.session_frames;
    if (s.intervals.size()) {
      const float v = float(s.intervals.back());
      s.history[s.history_next] = v;
      s.history_next = (s.history_next + 1) % kGraphBars, s.history_count = std::min<uint32_t>(s.history_count + 1, kGraphBars);
      s.recent[s.recent_next] = v;
      s.recent_next = (s.recent_next + 1) % uint32_t(s.recent.size()), s.recent_count = std::min<uint32_t>(s.recent_count + 1, uint32_t(s.recent.size()));
    }
    draw_overlay(fl.overlay, s);
    if (fl.overlay.map && s.extent.height >= kOverlayH * 4 &&
        (s.format == VK_FORMAT_B8G8R8A8_UNORM || s.format == VK_FORMAT_B8G8R8A8_SRGB)) {
      VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
      VkBufferImageCopy strip{};  // from edge to edge; a smaller window shows its left part
      strip.bufferRowLength = kOverlayW;
      strip.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      strip.imageExtent = {std::min(kOverlayW, s.extent.width), kOverlayH, 1};
      vkCmdCopyBufferToImage(cb, fl.overlay.buffer, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &strip);
    }
  }
  // Evidence of what the window shows: with GDK_CAPTURE_DIR, the swapchain image of presented frame
  // 64 (after the blit and the FPS overlay) is copied out and saved as window_frame64.ppm.
  compute::Buffer shot;
  const char* capture_dir = GDK_ENV("GDK_CAPTURE_DIR");
  if (const char* v = GDK_ENV("GDK_CAPTURE_PRESENTED"); v && std::string(v) == "0") capture_dir = nullptr;  // pacing runs
  const bool take_shot = capture_dir && s.frames.load() + 1 == 64;
  if (take_shot) {
    shot = compute::make_buffer(VkDeviceSize(s.extent.width) * s.extent.height * 4);
    if (shot.map) {
      barrier(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      VkBufferImageCopy c{};
      c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      c.imageExtent = {s.extent.width, s.extent.height, 1};
      vkCmdCopyImageToBuffer(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shot.buffer, 1, &c);
      barrier(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    }
  }
  barrier(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
  vkEndCommandBuffer(cb);
  const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.waitSemaphoreCount = 1, si.pWaitSemaphores = &fl.acquired, si.pWaitDstStageMask = &wait_stage;
  si.commandBufferCount = 1, si.pCommandBuffers = &cb;
  si.signalSemaphoreCount = 1, si.pSignalSemaphores = &fl.rendered;
  VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  pi.waitSemaphoreCount = 1, pi.pWaitSemaphores = &fl.rendered;
  pi.swapchainCount = 1, pi.pSwapchains = &s.swapchain, pi.pImageIndices = &index;
  VkResult r = VK_SUCCESS;
  if (may_defer && async_present() && recorder::presents_in_line() && !(take_shot && shot.map)) {  // (2026-12-27) it stands in the line behind what draws the picture (recorder.inl)
    fl.sent.store(false, std::memory_order_relaxed);
    s.last_item = recorder::post(recorder::Kind::send, [&s, &fl, cb, index] {
      const VkPipelineStageFlags at = VK_PIPELINE_STAGE_TRANSFER_BIT;
      VkSubmitInfo one{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      one.waitSemaphoreCount = 1, one.pWaitSemaphores = &fl.acquired, one.pWaitDstStageMask = &at;
      one.commandBufferCount = 1, one.pCommandBuffers = &cb, one.signalSemaphoreCount = 1, one.pSignalSemaphores = &fl.rendered;
      VkPresentInfoKHR to{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
      to.waitSemaphoreCount = 1, to.pWaitSemaphores = &fl.rendered, to.swapchainCount = 1, to.pSwapchains = &s.swapchain, to.pImageIndices = &index;
      std::lock_guard q(submit_lock());
      vkResetFences(device(), 1, &fl.done);
      VkResult r = fault::submit(queue(), 1, &one, fl.done);
      fl.sent.store(r == VK_SUCCESS, std::memory_order_release);
      if (const fault::QueueCall call{'q'}; r == VK_SUCCESS) r = vkQueuePresentKHR(queue(), &to);
      if (static std::atomic<int> told{0}; r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR && ++told <= 8) log::warn("present: submit / present ({})", int(r));
    });
  } else {
    recorder::drain(recorder::Why::present);  // (2026-12-26) what draws the picture is on the queue first
    fl.sent.store(true, std::memory_order_release);
    std::lock_guard q(submit_lock());
    vkResetFences(device(), 1, &fl.done);
    r = fault::submit(queue(), 1, &si, fl.done);
    if (const fault::QueueCall call{'q'}; r == VK_SUCCESS) r = vkQueuePresentKHR(queue(), &pi);
  }
  fl.cb = cb, fl.pending = true;
  if (r == VK_SUCCESS) intro::game_shown();
  // Synchronous (default): wait for this present now. GDK_PRESENT_ASYNC=1 with a caller that allows it:
  // the next use of this set waits instead (two frames later); a window capture always waits.
  if (!(may_defer && async_present()) || (take_shot && shot.map)) {
    fault::wait_fences(device(), 1, &fl.done, VK_TRUE, 1000000000ull);
    vkFreeCommandBuffers(device(), s.pool, 1, &fl.cb);
    fl.cb = VK_NULL_HANDLE, fl.pending = false;
  }
  if (take_shot && shot.map) {
    const std::string path = std::string(capture_dir) + "/window_frame64.ppm";
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
      std::fprintf(f, "P6\n%u %u\n255\n", s.extent.width, s.extent.height);
      const auto* px = static_cast<const uint8_t*>(shot.map);
      for (size_t t = 0; t < size_t(s.extent.width) * s.extent.height; ++t) {
        const uint8_t rgb[3] = {px[t * 4 + 2], px[t * 4 + 1], px[t * 4]};  // BGRA -> RGB
        std::fwrite(rgb, 1, 3, f);
      }
      std::fclose(f);
      log::info("present: window image of frame 64 saved to {}", path);
    }
  }
  if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
    if (error) *error = std::format("submit / present ({})", int(r));
    return false;
  }
  ++s.frames;
  recorder::turn(s.frames.load());
  chip_table::turn();
  return true;
}

bool flat_view() { return g_flat_view.load(); }
void request_capture() { ++g_capture_requests; }
bool take_capture_request() {
  int n = g_capture_requests.load();
  while (n > 0)
    if (g_capture_requests.compare_exchange_weak(n, n - 1)) return true;
  return false;
}
uint64_t presented() { return state().frames.load(); }

}  // namespace gdk::hle::vkhost::present
