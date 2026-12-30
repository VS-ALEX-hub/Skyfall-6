// See fault.h.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>

#include "hle/d3d12x/ab.h"
#include "hle/vkhost/fault.h"
#include "hle/vkhost/recorder.h"
#include "hle/vkhost/vkhost.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <format>
#include <map>
#include <tuple>
#include <string_view>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "common/log.h"

namespace gdk::hle::vkhost::fault {

int64_t QueueCall::now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
namespace {
struct Range {
  uint64_t size = 0, handle = 0, ms = 0;  // ms: GetTickCount64 of the event
  VkObjectType type = VK_OBJECT_TYPE_UNKNOWN;
  bool internal = false;
  uint32_t w = 0, h = 0, layers = 0;  // (2026-12-30) of an image that is gone (fault::shape)
  int format = 0;
};
struct Shape { uint32_t w = 0, h = 0, layers = 0; int format = 0; };
std::mutex g_shapes_lock;                                // an innermost lock, too
std::unordered_map<uint64_t, Shape>& g_shapes = *new std::unordered_map<uint64_t, Shape>;  // images that stand
struct NamesCost { std::atomic<uint64_t> seen{0}, kept{0}, ticks{0}; } g_names_cost;  // reports, those kept, QueryPerformanceCounter ticks in on_binding
std::mutex g_mutex;
std::multimap<uint64_t, Range>& g_live = *new std::multimap<uint64_t, Range>;  // (these three are never taken down) base address -> object
std::deque<std::pair<uint64_t, Range>>& g_freed = *new std::deque<std::pair<uint64_t, Range>>;  // the last ones unbound, oldest first
std::unordered_map<uint64_t, std::string>& g_notes = *new std::unordered_map<uint64_t, std::string>;  // object handle -> what it is
// (2026-12-23, speed) The driver reports from inside its own calls, most of them made by the submitting thread, and keeping the two tables took 2.5% of
// that thread (exec273: about 35 ms a frame). It only leaves the event here now; a thread of this file and every reader bring the tables up to date.
struct Event {
  uint64_t base;
  Range r;
  bool bind;
};
std::mutex g_inbox_lock;  // the innermost lock
// (2026-12-30) Registered behind the log and before the thread starts, so it runs before the log is taken down. The thread may have been ended by the system in the middle of its work (a library's end): never waited for longer.
std::mutex g_names_at_work;  // the thread's, while it does anything but sleep
std::atomic<bool> g_names_end{false};
void end_names() {
  g_names_end = true;
  for (int k = 0; k < 200; ++k) {
    if (g_names_at_work.try_lock()) return g_names_at_work.unlock();
    Sleep(1);
  }
}
std::vector<Event>& g_inbox = *new std::vector<Event>;  // (not taken down at exit: the driver still reports then)
void take_events() {  // g_mutex held
  static std::vector<Event>& in = *new std::vector<Event>;
  {
    std::lock_guard q(g_inbox_lock);
    in.swap(g_inbox);
  }
  for (Event& e : in) {
    if (e.bind) {
      g_live.emplace(e.base, e.r);
      continue;
    }
    auto [lo, hi] = g_live.equal_range(e.base);
    for (auto it = lo; it != hi; ++it)
      if (it->second.handle == e.r.handle || std::next(lo) == hi) {
        const Range was = e.r;
        e.r = it->second, e.r.ms = was.ms, e.r.w = was.w, e.r.h = was.h, e.r.layers = was.layers, e.r.format = was.format;
        g_live.erase(it);
        break;
      }
    g_freed.push_back({e.base, e.r});
    if (g_freed.size() > (enabled() ? 600000u : 30000u)) g_freed.pop_front();  // (the story reaches ~500,000 frees: about 30 MiB)
  }
  in.clear();  // (its room is used again)
}
std::vector<D3DKMT_HANDLE> g_devices;
std::atomic<uint64_t> g_events{0}, g_address{0};

using GetDeviceState = NTSTATUS(APIENTRY*)(D3DKMT_GETDEVICESTATE*);
GetDeviceState get_state() {
  static const auto f = reinterpret_cast<GetDeviceState>(GetProcAddress(LoadLibraryW(L"gdi32.dll"), "D3DKMTGetDeviceState"));
  return f;
}
const char* type_name(VkObjectType t) {
  switch (t) {
    case VK_OBJECT_TYPE_BUFFER: return "buffer";
    case VK_OBJECT_TYPE_IMAGE: return "image";
    case VK_OBJECT_TYPE_DEVICE_MEMORY: return "memory";
    case VK_OBJECT_TYPE_COMMAND_BUFFER: return "command buffer";
    case VK_OBJECT_TYPE_COMMAND_POOL: return "command pool";
    case VK_OBJECT_TYPE_DESCRIPTOR_POOL: return "descriptor pool";
    case VK_OBJECT_TYPE_DESCRIPTOR_SET: return "descriptor set";
    case VK_OBJECT_TYPE_PIPELINE: return "pipeline";
    case VK_OBJECT_TYPE_QUERY_POOL: return "query pool";
    case VK_OBJECT_TYPE_DEVICE: return "device";
    case VK_OBJECT_TYPE_QUEUE: return "queue";
    default: return "object";
  }
}
std::string text_of(uint64_t base, const Range& r) {
  auto n = g_notes.find(r.handle);
  std::string shape;
  if (r.w) shape = std::format(" {}x{}x{} format {}", r.w, r.h, r.layers, r.format);
  else if (r.type == VK_OBJECT_TYPE_IMAGE) {
    std::lock_guard g(g_shapes_lock);
    if (const auto s = g_shapes.find(r.handle); s != g_shapes.end()) shape = std::format(" {}x{}x{} format {}", s->second.w, s->second.h, s->second.layers, s->second.format);
  }
  return std::format("0x{:x} + 0x{:x} {} {}0x{:x}{}{}{}", base, r.size, type_name(r.type), int(r.type) > 0x3FFFFFFF ? "(extension type) " : "", r.handle, shape,
                     r.internal ? " (driver internal)" : "", n == g_notes.end() ? "" : " [" + n->second + "]");
}
VkBool32 VKAPI_PTR on_binding(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
  if (!d) return VK_FALSE;
  const bool all = enabled();
  if (!all && d->objectCount) {  // (2026-12-30, GDK_FAULT_NAMES) most reports are of command buffers: not theirs
    const VkObjectType t = d->pObjects[0].objectType;
    g_names_cost.seen.fetch_add(1, std::memory_order_relaxed);
    if (t != VK_OBJECT_TYPE_IMAGE && t != VK_OBJECT_TYPE_BUFFER && t != VK_OBJECT_TYPE_DEVICE_MEMORY) return VK_FALSE;
  }
  struct Clock { int64_t t0 = QueueCall::now(); ~Clock() { g_names_cost.ticks.fetch_add(uint64_t(QueueCall::now() - t0), std::memory_order_relaxed); } } clock;
  for (auto* p = static_cast<const VkBaseInStructure*>(d->pNext); p; p = p->pNext) {
    if (p->sType != VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT) continue;
    const auto& b = *reinterpret_cast<const VkDeviceAddressBindingCallbackDataEXT*>(p);
    Range r;
    r.size = b.size, r.ms = GetTickCount64(), r.internal = b.flags & VK_DEVICE_ADDRESS_BINDING_INTERNAL_OBJECT_BIT_EXT;
    if (d->objectCount) r.handle = d->pObjects[0].objectHandle, r.type = d->pObjects[0].objectType;
    if (!all && (b.baseAddress >> 44 & 0xF) == 0xF) continue;  // the title's memory (gpuva): thousands of pages a second, and known by their address
    if (r.type == VK_OBJECT_TYPE_IMAGE && b.bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_UNBIND_EXT) {  // (now: its handle may be another one's in a moment)
      std::lock_guard g(g_shapes_lock);
      if (const auto s = g_shapes.find(r.handle); s != g_shapes.end()) r.w = s->second.w, r.h = s->second.h, r.layers = s->second.layers, r.format = s->second.format;
    }
    g_names_cost.kept.fetch_add(1, std::memory_order_relaxed);
    ++g_events;
    std::lock_guard q(g_inbox_lock);
    g_inbox.push_back({b.baseAddress, r, b.bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT});
  }
  return VK_FALSE;
}
const char* execution_name(int s) {
  static const char* const n[] = {"?", "active", "reset", "HUNG", "stopped", "out of memory", "DMA fault", "DMA PAGE FAULT"};
  return s >= 0 && s < 8 ? n[s] : "?";
}
struct Sent { uint64_t value; const char* file; uint32_t line; std::chrono::steady_clock::time_point at; };
std::array<Sent, 256> g_sent{};
std::atomic<uint64_t> g_sent_n{0};
// (2026-12-25) Which submission the GPU was in: the queue's timeline value stands at the last one that ended.
std::string journal() {
  uint64_t done = 0;
  const VkSemaphore s = progress();
  const VkResult r = s ? vkGetSemaphoreCounterValue(device(), s, &done) : VK_NOT_READY;
  const uint64_t n = g_sent_n.load(std::memory_order_acquire), from = n > g_sent.size() ? n - g_sent.size() : 0;
  std::string t = std::format("the queue's timeline stands at {} ({}); submissions around it:", done, int(r));
  const auto now = std::chrono::steady_clock::now();
  uint32_t told = 0;
  for (uint64_t k = from; k < n; ++k) {
    const Sent& x = g_sent[k % g_sent.size()];
    if (r == VK_SUCCESS && done != UINT64_MAX ? x.value && x.value + 6 < done : k + 40 < n) continue;
    if (++told > 48) break;
    std::string_view f = x.file ? x.file : "";
    if (const size_t p = f.find_last_of("/\\"); p != f.npos) f.remove_prefix(p + 1);
    t += std::format("\n    {} {}:{} {:.1f} ms ago{}", x.value, f, x.line, std::chrono::duration<double, std::milli>(now - x.at).count(), x.value && x.value <= done && done != UINT64_MAX ? ", ended" : "");
  }
  return t;
}
void report(const char* where) {
  if (const auto trails = trail.load(std::memory_order_acquire)) log::error("GPU fault report: compute batches:{}", trails());
  log::error("GPU fault report: {}", journal());
  if (uint64_t used = 0, budget = 0; memory_budget(used, budget), budget) log::error("GPU fault report: GPU memory {} MiB used of a budget of {} MiB", used >> 20, budget >> 20);
  log::error("GPU fault report: device lost at {}; {} kernel graphics devices, {} address events", where, g_devices.size(), g_events.load());
  if (g_devices.empty()) find_devices();
  for (D3DKMT_HANDLE h : g_devices) {
    D3DKMT_GETDEVICESTATE s{};
    s.hDevice = h, s.StateType = D3DKMT_DEVICESTATE_EXECUTION;
    const NTSTATUS e = get_state()(&s);
    const int execution = e >= 0 ? int(s.ExecutionState) : -1;
    s = {}, s.hDevice = h, s.StateType = D3DKMT_DEVICESTATE_PAGE_FAULT;
    const NTSTATUS f = get_state()(&s);
    const auto& p = s.PageFaultState;
    log::error("GPU fault report: kernel device 0x{:x}: execution state {} ({}); page fault query 0x{:x}: address 0x{:x}, stage {}, bind table entry 0x{:x}, "
               "flags 0x{:x}, error 0x{:x}, sequence 0x{:x}", uint32_t(h), execution, execution_name(execution), uint32_t(f), uint64_t(p.FaultedVirtualAddress),
               int(p.FaultedPipelineStage), uint32_t(p.FaultedBindTableEntry), uint32_t(p.PageFaultFlags), *reinterpret_cast<const uint32_t*>(&p.FaultErrorCode),
               uint64_t(p.FaultedPrimitiveAPISequenceNumber));
    if (f >= 0 && p.FaultedVirtualAddress) g_address = p.FaultedVirtualAddress, log::error("GPU fault report: at that address:{}", describe(p.FaultedVirtualAddress));
  }
  log::error("GPU fault report: the 4 GiB windows of the address space:{}", windows());
  if (names()) {  // (2026-12-30) whatever went just before
    std::lock_guard g(g_mutex);
    take_events();
    std::string t;
    size_t n = 0;
    const uint64_t now = GetTickCount64();
    for (auto it = g_freed.rbegin(); it != g_freed.rend() && it->second.ms + 1000 >= now; ++it)
      if (++n <= 60) t += std::format("\n    {} ms ago: ", now - it->second.ms) + text_of(it->first, it->second);
    log::error("GPU fault report: {} images, buffers and pieces of memory went in the last second:{}", n, t);
  }
}
}  // namespace

static std::atomic<uint64_t> g_progress{0};  // the last value a submission was given
double start_early_ms() {
  static const double ms = [] { const char* v = std::getenv("GDK_START_EARLY_MS"); return v && *v ? std::strtod(v, nullptr) : 0.0; }();
  return ms;
}
VkSemaphore progress() {
  static const VkSemaphore s = [] {
    VkSemaphore made = VK_NULL_HANDLE;
    if (start_early_ms() <= 0) return made;
    VkSemaphoreTypeCreateInfo t{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    t.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo i{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    i.pNext = &t;
    if (vkCreateSemaphore(device(), &i, nullptr, &made) != VK_SUCCESS) made = VK_NULL_HANDLE;
    log::info("vkhost: work is started early on an idle GPU from {} ms on (GDK_START_EARLY_MS){}", start_early_ms(), made ? "" : ": no semaphore for it, off");
    return made;
  }();
  return s;
}
uint64_t next_progress() { return ++g_progress; }
void submitted(uint64_t value, const std::source_location& at) {
  if (!names()) return;
  const uint64_t k = g_sent_n.load(std::memory_order_relaxed);
  g_sent[k % g_sent.size()] = {value, at.file_name(), at.line(), std::chrono::steady_clock::now()};
  g_sent_n.store(k + 1, std::memory_order_release);
}
bool queue_idle() {
  if (recorder::sending()) return false;  // (2026-12-26) a submission is on its way there
  const VkSemaphore s = progress();
  uint64_t done = 0;
  return s && vkGetSemaphoreCounterValue(device(), s, &done) == VK_SUCCESS && done >= g_progress.load(std::memory_order_acquire);
}
// ---- joined submissions (fault.h) ----------------------------------------------------------------
namespace {
struct Held {  // (submit_lock)
  std::vector<VkCommandBuffer> cbs;
  std::vector<std::pair<VkFence, VkResult*>> batches;
  double ms = 0;
  uint64_t value = 0;                               // of progress(), the last one's
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer between = VK_NULL_HANDLE;         // recorded once: what one batch wrote is there for the next one and for the processor
  bool refused = false;
  int64_t since = 0;                                // for the log
  uint64_t told_held = 0, told_sent = 0;
  enum Why : size_t { full, chip, waiter, quiet, other, whys };
  std::array<uint32_t, whys> why{};
};
Held& held() { static Held& h = *new Held; return h; }
std::atomic<uint64_t> g_went_last{0}, g_went_before{0};  // the values of the last two submissions on the queue
std::atomic<uint64_t> g_join_held{0}, g_join_sent{0};
std::atomic<int> g_join_forced{-1};
constexpr double kHoldMs = 60, kQuietUs = 200;
size_t join_most() {
  static const int n = [] { const char* v = std::getenv("GDK_JOIN_BATCHES"); return v && *v ? std::clamp(std::atoi(v), 0, 16) : 4; }();
  const int f = g_join_forced.load(std::memory_order_relaxed);
  return size_t(f >= 0 ? f : d3d12x::ab_new_way(3) ? n : 0);
}
bool chip_behind() {  // whether two submissions or more are not over
  uint64_t done = 0;
  const VkSemaphore s = progress();
  return s && vkGetSemaphoreCounterValue(device(), s, &done) == VK_SUCCESS && done < g_went_before.load(std::memory_order_relaxed);
}
bool make_between(Held& h) {
  if (h.between || h.refused) return h.between != VK_NULL_HANDLE;
  VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  ci.queueFamilyIndex = queue_family();
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  VkCommandBuffer cb = VK_NULL_HANDLE;
  h.refused = vkCreateCommandPool(device(), &ci, nullptr, &h.pool) != VK_SUCCESS;
  if (h.refused) return false;
  ca.commandPool = h.pool, ca.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(device(), &ca, &cb) != VK_SUCCESS) return h.refused = true, false;
  VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bb.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;  // (several times in one submission, and in several on their way)
  vkBeginCommandBuffer(cb, &bb);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};  // (add_update in compute.cpp: only this kind takes the chip's cache back to memory)
  mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  if (vkEndCommandBuffer(cb) != VK_SUCCESS) return h.refused = true, false;
  return h.between = cb, true;
}
void tell_joins(Held& h) {
  const int64_t now = QueueCall::now();
  static const double seconds = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1.0 / double(f.QuadPart); }();
  if (!h.since) h.since = now;
  const double s = double(now - h.since) * seconds;
  if (s < 10) return;
  const uint64_t n = g_join_held.load(std::memory_order_relaxed), sent = g_join_sent.load(std::memory_order_relaxed);
  log::info("vkhost: joined submissions, last {:.0f} s: {} batches went in {} submissions; sent because of: as many as go together {}, the chip has only one left {}, somebody waits {}, nothing new came {}, "
            "something else on the queue {}", s, n - h.told_held, sent - h.told_sent, h.why[Held::full], h.why[Held::chip], h.why[Held::waiter], h.why[Held::quiet], h.why[Held::other]);
  h.told_held = n, h.told_sent = sent, h.why = {}, h.since = now;
}
VkResult let_go_for(Held::Why why) {  // (submit_lock)
  Held& h = held();
  holding.store(false, std::memory_order_relaxed), asked_for.store(false, std::memory_order_relaxed);
  if (h.batches.empty()) return VK_SUCCESS;
  const VkSemaphore s = progress();
  VkTimelineSemaphoreSubmitInfo ti{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
  ti.signalSemaphoreValueCount = 1, ti.pSignalSemaphoreValues = &h.value;
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.pNext = &ti, si.signalSemaphoreCount = 1, si.pSignalSemaphores = &s;
  si.commandBufferCount = uint32_t(h.cbs.size()), si.pCommandBuffers = h.cbs.data();
  const auto put = [&](uint32_t n, VkFence f) {  // nobody can be told of a failure any more in time: out of memory it tries again for a second (as send_fence does)
    VkResult r = VK_SUCCESS;
    for (int k = 0; k < 200; ++k) {
      if (k) Sleep(5);
      const QueueCall call{'s'};
      r = check(vkQueueSubmit(queue(), n, n ? &si : nullptr, f), "submit");
      if (r == VK_SUCCESS || r == VK_ERROR_DEVICE_LOST) break;
    }
    return r;
  };
  const VkResult r = put(1, h.batches.back().first);
  if (r == VK_SUCCESS) went(h.value);
  else log::error("vkhost: {} batches did not reach the queue ({}): nothing of them runs", h.batches.size(), int(r));
  for (size_t k = 0; k + (r == VK_SUCCESS ? 1 : 0) < h.batches.size(); ++k) {
    if (r != VK_SUCCESS && h.batches[k].second) *h.batches[k].second = r;
    put(0, h.batches[k].first);  // (behind the work of all: it is over when they are)
  }
  g_join_held.fetch_add(h.batches.size(), std::memory_order_relaxed), g_join_sent.fetch_add(1, std::memory_order_relaxed);
  ++h.why[why], h.cbs.clear(), h.batches.clear(), h.ms = 0;
  tell_joins(h);
  return r;
}
}  // namespace
void went(uint64_t value) { g_went_before.store(g_went_last.exchange(value, std::memory_order_relaxed), std::memory_order_relaxed); }
void force_joins(int batches) { g_join_forced.store(batches); }
JoinStats join_stats() { return {g_join_held.load(), g_join_sent.load()}; }
VkResult let_go() { return let_go_for(Held::other); }
uint64_t marker_value() {
  constexpr double kRideMs = 6;  // estimated: so much later at most the title sees that the work before was done
  if (!progress()) return 0;
  const Held& h = held();
  const bool any = !h.batches.empty(), rides = any && h.ms <= kRideMs;
  (rides ? markers_rode : any ? markers_sent : markers_alone).fetch_add(1, std::memory_order_relaxed);
  if (any && !rides) let_go_for(Held::other);
  return g_progress.load(std::memory_order_acquire);
}
bool wait_progress(uint64_t value) {
  const hitches::Scope time_of(hitches::chip);
  const VkSemaphore s = progress();
  VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
  wi.semaphoreCount = 1, wi.pSemaphores = &s, wi.pValues = &value;
  for (;;) {
    const VkResult r = check(vkWaitSemaphores(device(), &wi, 500'000'000ull), "marker wait");
    if (r != VK_TIMEOUT) return r == VK_SUCCESS;
    if (lost.load()) return false;
  }
}
void tend(double idle_us) {
  if (!holding.load(std::memory_order_relaxed)) return;
  const Held::Why why = asked_for.load(std::memory_order_acquire) ? Held::waiter : !chip_behind() ? Held::chip : idle_us >= kQuietUs ? Held::quiet : Held::whys;
  if (why == Held::whys) return;
  std::lock_guard q(submit_lock());
  let_go_for(why);
}
VkResult submit_joined(VkQueue q, const VkSubmitInfo* si, VkFence f, const Join& j, const std::source_location& at) {
  Held& h = held();
  const size_t most = join_most();
  if (most < 2 || !f || !recorder::here() || !progress() || si->pNext || si->waitSemaphoreCount || si->signalSemaphoreCount || !make_between(h)) return submit(q, 1, si, f, at);
  if (const auto up = uploads_first.load(std::memory_order_acquire)) up();            // (these two let go what is held if they have something for the queue: it was given before)
  if (const auto first = before_submit.load(std::memory_order_acquire)) first();
  if (!h.batches.empty() && h.ms + j.ms > kHoldMs) let_go_for(Held::full);
  const uint64_t v = next_progress();
  submitted(v, at);
  const VkSubmitInfo* const with = stamped(si, v, at);
  if (!h.cbs.empty()) h.cbs.push_back(h.between);
  h.cbs.insert(h.cbs.end(), with->pCommandBuffers, with->pCommandBuffers + with->commandBufferCount);
  h.batches.push_back({f, j.result}), h.ms += j.ms, h.value = v;
  holding.store(true, std::memory_order_relaxed);
  if (h.batches.size() >= most || h.ms >= kHoldMs) let_go_for(Held::full);
  else if (!chip_behind()) let_go_for(Held::chip);
  return VK_SUCCESS;  // (a failure is said where the batch's owner looks)
}
// ---- the chip's time, all of it (fault.h) --------------------------------------------------------
QueueAccount account_of(std::vector<QueueWork> work, std::vector<TimedPiece> pieces, double us_a_tick) {
  QueueAccount a;
  const auto ms = [&](uint64_t ticks) { return double(ticks) * us_a_tick / 1000.0; };
  std::erase_if(work, [](const QueueWork& w) { return w.end < w.begin; });
  std::erase_if(pieces, [](const TimedPiece& p) { return p.end < p.begin; });
  if (work.empty()) return a;
  std::sort(work.begin(), work.end(), [](const auto& x, const auto& y) { return x.begin < y.begin; });
  std::sort(pieces.begin(), pieces.end(), [](const auto& x, const auto& y) { return x.begin < y.begin; });
  uint64_t over = work.front().begin;  // everything so far had ended by then
  char before = 0;
  size_t from = 0;
  for (const QueueWork& w : work) {
    if (before && w.begin > over && ms(w.begin - over) < 5000) {  // (longer: the chip's counter began anew, as it does once an hour)
      const uint64_t gap = w.begin - over, late = w.submitted > over ? std::min(w.submitted - over, gap) : 0;
      a.span_ms += ms(gap);
      auto& pair = a.between[{before, w.kind}];
      if (late) ++a.late, a.late_ms += ms(late), pair.late_ms += ms(late);
      if (gap > late) ++pair.n, a.waits_us.push_back(ms(gap - late) * 1000.0), a.handed_ms += ms(gap - late), pair.handed_ms += ms(gap - late);
    }
    QueueAccount::Kind& k = a.kinds[w.kind];
    const uint64_t start = std::max(w.begin, std::min(over, w.end));
    ++k.n, k.ms += ms(w.end - start), a.span_ms += ms(w.end - start);
    while (from < pieces.size() && pieces[from].end <= start) ++from;
    uint64_t at = start;
    const auto gap = [&](uint64_t to, uint32_t what) {
      if (to <= at) return;
      const double t = ms(to - at);
      if (w.kind != 'c') { k.ahead += t; return; }
      if (t * 1000.0 <= QueueAccount::kShortUs) { ++a.shorts, a.short_ms += t; return; }
      auto& g = a.gaps[what];
      ++g.n, g.ms += t;
    };
    for (size_t p = from; p < pieces.size() && pieces[p].begin < w.end; ++p) {
      if (pieces[p].kind != w.kind || pieces[p].end <= at) continue;
      gap(pieces[p].begin, pieces[p].what);
      const uint64_t start_of = std::max(at, pieces[p].begin), end_of = std::min(w.end, pieces[p].end);
      k.timed += ms(end_of - start_of), at = end_of;
    }
    if (w.kind == 'c') gap(w.end, ~0u);
    over = std::max(over, w.end), before = w.kind;
  }
  std::sort(a.waits_us.begin(), a.waits_us.end());
  return a;
}
std::string text_of(const QueueAccount& a) {
  const auto name = [](char k) { return k == 'c' ? "dispatches" : k == 'b' ? "draws" : k == 'u' ? "uploads" : k == 'p' ? "pictures" : "others"; };
  uint32_t all = 0;
  for (const auto& [k, x] : a.kinds) all += x.n;
  std::string t = std::format("{:.1f} s, {} submissions:", a.span_ms / 1000.0, all);
  for (const auto& [k, x] : a.kinds) {
    t += std::format(" {} {:.0f} ms in {}", name(k), x.ms, x.n);
    if (k == 'c') {
      std::vector<std::pair<double, uint32_t>> top;
      double longer = 0;
      uint32_t n = 0;
      for (const auto& [what, g] : a.gaps) top.push_back({g.ms, what}), longer += g.ms, n += g.n;
      std::sort(top.rbegin(), top.rend());
      t += std::format(" ({:.0f} by their own stamps; {:.0f} in {} gaps of up to {:.0f} us; {:.0f} in {} longer ones, ahead of", x.timed, a.short_ms, a.shorts, QueueAccount::kShortUs, longer, n);
      for (size_t i = 0; i < top.size() && i < 10; ++i)
        t += std::format("{} {} ms/{}", top[i].second == ~0u ? " a batch's end" : top[i].second == 4000000000u ? " a set" : std::format(" pso {}", top[i].second), std::lround(top[i].first), a.gaps.at(top[i].second).n);
      t += ")";
    } else if (k == 'b') {
      t += std::format(" ({:.0f} by their own stamps, {:.0f} ahead of the draws: counts, mesh programs)", x.timed, x.ahead);
    }
    t += ";";
  }
  t += std::format(" nothing there {:.0f} ms ({} times); sent and not begun {:.0f} ms ({} times, {:.0f} us in the middle):", a.late_ms, a.late, a.handed_ms, a.waits_us.size(),
                   a.waits_us.empty() ? 0.0 : a.waits_us[a.waits_us.size() / 2]);
  for (const auto& [k, x] : a.between) t += std::format(" {}>{} {:.0f}+{:.0f} ms/{}", name(k.first), name(k.second), x.late_ms, x.handed_ms, x.n);
  return t;
}
namespace {
struct ChipTime {
  static constexpr double kMeasured = 10, kSettling = 4, kPause = 16;  // seconds: stamps on, those on their way come in, nothing
  static constexpr uint32_t kPlaces = 768;
  struct Place { VkCommandBuffer open = VK_NULL_HANDLE, close = VK_NULL_HANDLE; };
  struct Sent { uint32_t place; char kind; uint64_t value; int64_t qpc; };
  bool tried = false, able = false;
  VkQueryPool pool = VK_NULL_HANDLE;
  VkCommandPool cmds = VK_NULL_HANDLE;
  std::vector<Place> places;
  std::vector<uint32_t> free;
  std::deque<Sent> on_way;
  std::vector<QueueWork> work;
  std::vector<VkCommandBuffer> cbs;
  VkSubmitInfo with{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  uint64_t left_out = 0, gpu0 = 0;
  int64_t cpu0 = 0, since = 0;  // performance counter
  std::mutex pieces_lock;
  std::vector<TimedPiece> pieces;  // (pieces_lock)
};
ChipTime& chip_time() { static ChipTime& t = *new ChipTime; return t; }
std::atomic<bool> g_pieces_wanted{false};
}  // namespace
bool account_running() { return g_pieces_wanted.load(std::memory_order_relaxed); }  // (2026-12-29, chip_table.h)
namespace {
int account_mode() {
  static const int m = [] { const char* v = std::getenv("GDK_QUEUE_ACCOUNT"); return v && *v ? std::atoi(v) : 1; }();
  return m;
}
double qpc_seconds(int64_t ticks) {
  static const double s = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1.0 / double(f.QuadPart); }();
  return double(ticks) * s;
}
char kind_of(const std::source_location& at) {
  const std::string_view f = at.function_name(), file = at.file_name();
  const auto in = [&](std::string_view t) { return f.find(t) != f.npos; };
  return in("submit_parts") ? 'b' : in("ComputeBatch::submit") || in("ComputeBatch::Impl::send") ? 'c' : in("upload") ? 'u' : file.find("present.cpp") != file.npos ? 'p' : 'o';
}
bool make_place(ChipTime& t) {  // two command buffers, recorded once: the place's queries are reset and the first stamp written; the second stamp
  if (!t.pool) {
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP, qi.queryCount = 2 * ChipTime::kPlaces;
    VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    ci.queueFamilyIndex = queue_family();
    if (vkCreateQueryPool(device(), &qi, nullptr, &t.pool) != VK_SUCCESS || vkCreateCommandPool(device(), &ci, nullptr, &t.cmds) != VK_SUCCESS) return false;
  }
  const uint32_t k = uint32_t(t.places.size());
  if (k >= ChipTime::kPlaces) return false;
  VkCommandBuffer two[2] = {};
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = t.cmds, ca.commandBufferCount = 2;
  if (vkAllocateCommandBuffers(device(), &ca, two) != VK_SUCCESS) return false;
  const VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  vkBeginCommandBuffer(two[0], &bb);
  vkCmdResetQueryPool(two[0], t.pool, 2 * k, 2);
  vkCmdWriteTimestamp(two[0], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, t.pool, 2 * k);
  const VkResult a = vkEndCommandBuffer(two[0]);
  vkBeginCommandBuffer(two[1], &bb);
  vkCmdWriteTimestamp(two[1], VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, t.pool, 2 * k + 1);
  const VkResult b = vkEndCommandBuffer(two[1]);
  t.places.push_back({two[0], two[1]});
  if (a != VK_SUCCESS || b != VK_SUCCESS) return false;  // (its place is never given out)
  t.free.push_back(k);
  return true;
}
void take_stamps(ChipTime& t) {  // of the submissions that are over
  uint64_t done = 0;
  if (t.on_way.empty() || vkGetSemaphoreCounterValue(device(), progress(), &done) != VK_SUCCESS) return;
  const int64_t now = QueueCall::now();
  if ((!t.cpu0 || qpc_seconds(now - t.cpu0) > 1.0) && !clocks(t.gpu0, t.cpu0)) t.cpu0 = 0;
  while (!t.on_way.empty() && t.on_way.front().value <= done) {
    const ChipTime::Sent s = t.on_way.front();
    t.on_way.pop_front(), t.free.push_back(s.place);
    uint64_t v[2] = {};
    if (vkGetQueryPoolResults(device(), t.pool, 2 * s.place, 2, sizeof v, v, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS || !s.kind) continue;
    // when the call was made, in the chip's ticks; clocks that cannot be compared: as if it had been in time
    const uint64_t sent = t.cpu0 ? t.gpu0 + uint64_t(int64_t(qpc_seconds(s.qpc - t.cpu0) * 1e9 / info().timestamp_period_ns)) : 0;
    t.work.push_back({s.kind, sent, v[0], v[1]});
  }
}
}  // namespace
namespace {
void measure_from(ChipTime& t, int64_t now) {  // what is still on its way belongs to the time before
  for (auto& s : t.on_way) s.kind = 0;
  t.work.clear(), t.since = now;
  { std::lock_guard g(t.pieces_lock); t.pieces.clear(); }
  g_pieces_wanted.store(true);
}
}  // namespace
QueueAccount take_account(bool again) {
  ChipTime& t = chip_time();
  take_stamps(t);
  std::vector<TimedPiece> pieces;
  { std::lock_guard g(t.pieces_lock); pieces.swap(t.pieces); }
  std::vector<QueueWork> work = std::exchange(t.work, {});
  if (again && t.able) measure_from(t, QueueCall::now());
  return account_of(std::move(work), std::move(pieces), info().timestamp_period_ns * 1e-3);
}
void timed_piece(char kind, uint32_t what, uint64_t begin, uint64_t end) {
  if (!g_pieces_wanted.load(std::memory_order_relaxed)) return;
  ChipTime& t = chip_time();
  std::lock_guard g(t.pieces_lock);
  if (t.pieces.size() < 400000) t.pieces.push_back({kind, what, begin, end});
}
const VkSubmitInfo* stamped(const VkSubmitInfo* si, uint64_t value, const std::source_location& at) {
  if (!account_mode()) return si;
  ChipTime& t = chip_time();
  const int64_t now = QueueCall::now();
  if (!t.tried) t.tried = true, t.able = make_place(t), t.since = now, g_pieces_wanted.store(t.able);
  if (!t.able) return si;
  const double s = qpc_seconds(now - t.since);
  if (s >= ChipTime::kMeasured) {
    take_stamps(t);
    if (s < ChipTime::kMeasured + ChipTime::kSettling) return si;
    if (g_pieces_wanted.exchange(false)) {
      const uint64_t left = std::exchange(t.left_out, 0);
      log::info("vkhost: the chip's time, {}{}", text_of(take_account()), left ? std::format(" ({} submissions without stamps)", left) : "");
    }
    if (account_mode() < 2 && s < ChipTime::kMeasured + ChipTime::kSettling + ChipTime::kPause) return si;
    measure_from(t, now);
  }
  if (!si->commandBufferCount) return si;
  if (t.on_way.size() >= 16) take_stamps(t);
  if (t.free.empty() && !make_place(t)) return ++t.left_out, si;
  const uint32_t k = t.free.back();
  t.free.pop_back();
  t.cbs.assign(1, t.places[k].open);
  t.cbs.insert(t.cbs.end(), si->pCommandBuffers, si->pCommandBuffers + si->commandBufferCount);
  t.cbs.push_back(t.places[k].close);
  t.with = *si;
  t.with.commandBufferCount = uint32_t(t.cbs.size()), t.with.pCommandBuffers = t.cbs.data();
  t.on_way.push_back({k, kind_of(at), value, now});
  return &t.with;
}
bool enabled() {
  static const bool on = [] { const char* v = std::getenv("GDK_VK_FAULT_REPORT"); return v && *v == '1'; }();
  return on;
}
bool names() {
  static const bool on = [] { const char* v = std::getenv("GDK_FAULT_NAMES"); return !(v && *v == '0'); }() || enabled();
  return on;
}
void shape(uint64_t image, uint32_t w, uint32_t h, uint32_t layers, int format) {
  if (!names() || !image) return;
  std::lock_guard g(g_shapes_lock);
  g_shapes[image] = {w, h, layers, format};
}
void name(uint64_t handle, std::string text) {
  if (!handle) return;
  std::lock_guard g(g_mutex);
  g_notes[handle] = std::move(text);
}
uint64_t place_of(uint64_t handle) {
  std::lock_guard g(g_mutex);
  take_events();
  for (const auto& [base, r] : g_live) if (r.handle == handle && !r.internal) return base;
  return 0;
}
std::string names_cost() {
  static const double ms = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e3 / double(f.QuadPart); }();
  std::lock_guard g(g_mutex);
  take_events();
  return std::format("{} reports of the driver, {} kept, {:.2f} ms in all threads together; {} pieces stand, {} that went are remembered", g_names_cost.seen.exchange(0), g_names_cost.kept.exchange(0),
                     double(g_names_cost.ticks.exchange(0)) * ms, g_live.size(), g_freed.size());
}
void create_messenger(VkInstance instance) {
  auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
  if (!create) return;
  VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
  mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT;
  mi.pfnUserCallback = on_binding;
  VkDebugUtilsMessengerEXT m = VK_NULL_HANDLE;
  const VkResult r = create(instance, &mi, nullptr, &m);
  log::info("vkhost: {}: address reports {}", enabled() ? "GDK_VK_FAULT_REPORT" : "GDK_FAULT_NAMES", r == VK_SUCCESS ? "on" : std::format("refused ({})", int(r)));
  static std::once_flag once;
  std::call_once(once, [] {
    std::atexit(end_names);
    const HANDLE h = CreateThread(
        nullptr, 0,
        [](void*) -> DWORD {
          for (uint32_t k = 1;; ++k) {
            Sleep(200);
            std::lock_guard work(g_names_at_work);
            if (g_names_end) return 0;
            if (k % 50 == 0 && !lost.load()) log::info("vkhost: what lies where on the chip (GDK_FAULT_NAMES), last 10 s: {}", names_cost());
            std::lock_guard g(g_mutex);
            take_events();
          }
        },
        nullptr, 0, nullptr);
    if (h) CloseHandle(h);
  });
}
void find_devices() {
  // Kernel graphics handles are table indices (bits 6..29) with a small instance tag in the top bits; the state query refuses anything that is
  // not a device of this process, so the live ones are simply asked for.
  const auto f = get_state();
  if (!f) return;
  std::vector<D3DKMT_HANDLE> found;
  for (uint32_t tag = 0; tag < 4; ++tag)
    for (uint32_t i = 0; i < 0x4000; ++i) {
      D3DKMT_GETDEVICESTATE s{};
      s.hDevice = tag << 30 | i << 6, s.StateType = D3DKMT_DEVICESTATE_EXECUTION;
      if (s.hDevice && f(&s) >= 0) found.push_back(s.hDevice);
    }
  std::string t;
  for (auto h : found) t += std::format(" 0x{:x}", uint32_t(h));
  log::info("vkhost: kernel graphics devices of this process:{}", found.empty() ? " none found" : t);
  g_devices = std::move(found);
}
void note(uint64_t handle, std::string text) {
  if (!enabled() || !handle) return;
  std::lock_guard g(g_mutex);
  g_notes[handle] = std::move(text);
}
uint64_t address() { return g_address; }
std::string object(uint64_t handle) {
  std::lock_guard g(g_mutex);
  take_events();
  std::string t;
  for (const auto& [base, r] : g_live) if (r.handle == handle) t += (t.empty() ? "" : "; ") + text_of(base, r);
  if (!t.empty()) return t;
  for (auto it = g_freed.rbegin(); it != g_freed.rend(); ++it) if (it->second.handle == handle) return "FREED: " + text_of(it->first, it->second);
  auto n = g_notes.find(handle);
  return n == g_notes.end() ? std::format("0x{:x} (no address known)", handle) : n->second + " (no address known)";
}
std::string windows() {
  std::lock_guard g(g_mutex);
  take_events();
  struct Sum { uint32_t n = 0; uint64_t lo = ~0ull, hi = 0, bytes = 0; };
  std::map<std::tuple<uint64_t, int, bool>, Sum> all;
  for (const auto& [base, r] : g_live) {
    Sum& s = all[{base >> 32, int(r.type), r.internal}];
    ++s.n, s.lo = std::min(s.lo, base), s.hi = std::max(s.hi, base + r.size), s.bytes += r.size;
  }
  std::string t;
  for (const auto& [k, s] : all)
    t += std::format("\n  0x{:x}: {} {}{}{}: {} KiB between 0x{:x} and 0x{:x}", std::get<0>(k) << 32, s.n, type_name(VkObjectType(std::get<1>(k))),
                     type_name(VkObjectType(std::get<1>(k))) == std::string_view("object") ? std::format(" (type {})", std::get<1>(k)) : "", std::get<2>(k) ? " (driver internal)" : "",
                     s.bytes >> 10, s.lo, s.hi);
  return t;
}
std::string describe(uint64_t a) {
  std::lock_guard g(g_mutex);
  take_events();
  std::string t;
  int n = 0;
  for (const auto& [base, r] : g_live)
    if (a >= base && a < base + r.size && ++n <= 12) t += "\n    live: " + text_of(base, r) + std::format(", offset 0x{:x}", a - base);
  if (!n) {
    auto it = g_live.upper_bound(a);
    if (it != g_live.end()) t += "\n    next above: " + text_of(it->first, it->second);
    if (it != g_live.begin()) --it, t += "\n    next below: " + text_of(it->first, it->second) + std::format(", ends 0x{:x} before", a - it->first - it->second.size);
  }
  {  // what lives in the 4 GiB region of the address (the driver keeps each of its 32-bit heaps in one), by kind
    struct Sum { uint32_t n = 0; uint64_t lo = ~0ull, hi = 0, bytes = 0; };
    std::map<std::pair<int, bool>, Sum> live, freed;
    const uint64_t lo = a & ~0xFFFFFFFFull, hi = lo + 0x100000000ull;
    auto add = [](Sum& s, uint64_t base, const Range& r) { ++s.n, s.lo = std::min(s.lo, base), s.hi = std::max(s.hi, base + r.size), s.bytes += r.size; };
    for (auto it = g_live.lower_bound(lo); it != g_live.end() && it->first < hi; ++it) add(live[{int(it->second.type), it->second.internal}], it->first, it->second);
    for (const auto& [base, r] : g_freed) if (base >= lo && base < hi) add(freed[{int(r.type), r.internal}], base, r);
    for (const auto* m : {&live, &freed})
      for (const auto& [k, s] : *m)
        t += std::format("\n    region 0x{:x}: {} {} {}{}: {} KiB between 0x{:x} and 0x{:x}", lo, s.n, m == &live ? "live" : "freed", type_name(VkObjectType(k.first)),
                         k.second ? " (driver internal)" : "", s.bytes >> 10, s.lo, s.hi);
  }
  n = 0;
  const uint64_t now = GetTickCount64();
  for (auto it = g_freed.rbegin(); it != g_freed.rend(); ++it)
    if (a >= it->first && a < it->first + it->second.size && ++n <= 12)
      t += "\n    FREED " + std::to_string(now - it->second.ms) + " ms ago: " + text_of(it->first, it->second) + std::format(", offset 0x{:x}", a - it->first);
  // (2026-12-25) exec325, 326, 330, 335, 337: 0x16000 to 0x2d000 behind the start of the programs' window of 270 MiB, each time behind the end of a small living program. Were
  // that a place inside a program whose own start was left out, the program would be longer than this offset: these are.
  if (a >> 32 == 0x8000) {
    const uint64_t offset = a & 0xFFFFFFFF;
    std::vector<std::pair<uint64_t, std::string>> longer;
    for (auto it = g_live.lower_bound(a - offset); it != g_live.end() && it->first < a - offset + 0x100000000ull; ++it)
      if (it->second.size > offset) longer.push_back({it->second.size, text_of(it->first, it->second)});
    std::sort(longer.begin(), longer.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    t += std::format("\n    {} living programs are longer than 0x{:x}; the longest:", longer.size(), offset);
    for (size_t k = 0; k < std::min<size_t>(longer.size(), 60); ++k) t += "\n      " + longer[k].second;
  }
  // (2026-12-25) The neighbours, with their age: is what lay there just made, just let go, or as old as the run?
  n = 0;
  for (auto it = g_live.lower_bound(a > 0x40000 ? a - 0x40000 : 0); it != g_live.end() && it->first < a + 0x40000 && ++n <= 40; ++it)
    t += std::format("\n    near, live for {} ms: ", now - it->second.ms) + text_of(it->first, it->second);
  n = 0;
  for (auto it = g_freed.rbegin(); it != g_freed.rend() && n < 40; ++it)
    if (it->first + it->second.size > a - std::min<uint64_t>(a, 0x40000) && it->first < a + 0x40000 && ++n)
      t += std::format("\n    near, FREED {} ms ago: ", now - it->second.ms) + text_of(it->first, it->second);
  return t.empty() ? " (no object known)" : t;
}
VkResult check(VkResult r, const char* where) {
  if (r == VK_ERROR_DEVICE_LOST) {
    lost.store(true);
    static std::once_flag once;
    std::call_once(once, [&] { report(where); });
  }
  return r;
}
}  // namespace gdk::hle::vkhost::fault
