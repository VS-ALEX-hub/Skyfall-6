#pragma once
// (2026-12-22) What the GPU faulted on. When the device is lost, Windows keeps the state of the kernel device (hung, reset, page fault) and, for
// a page fault, the faulting GPU address and pipeline stage (D3DKMTGetDeviceState). With GDK_VK_FAULT_REPORT=1 the driver also reports the GPU
// address range of every Vulkan object (VK_EXT_device_address_binding_report), so the address can be named, freed objects included.

#include <vulkan/vulkan.h>

#include "common/hitches.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <source_location>
#include <string>
#include <utility>
#include <vector>

namespace gdk::hle::vkhost::fault {

bool enabled();                          // GDK_VK_FAULT_REPORT=1
// (2026-12-30) The play that ended at 19:26:01 with a page fault at 0xb80274e7a000 could not say what lay there: GDK_VK_FAULT_REPORT is a tool for finding faults (marks behind every piece of work) and was off.
// GDK_FAULT_NAMES, on by itself, keeps the little that names the address: where every image, buffer and piece of memory lies and what lay there until a moment ago, an image with its size and format. 0: off.
bool names();                                          // that, or GDK_VK_FAULT_REPORT=1
void shape(uint64_t image, uint32_t w, uint32_t h, uint32_t layers, int format);  // an image just made (nothing unless names())
void name(uint64_t handle, std::string text);          // what an object is, told when the device is lost
uint64_t place_of(uint64_t handle);                    // where a living object lies, 0: not known (the self-test)
std::string names_cost();                              // of the last 10 s and more
void create_messenger(VkInstance);       // after vkCreateInstance (VK_EXT_debug_utils enabled)
void find_devices();                     // after vkCreateDevice: this process's kernel graphics devices
void note(uint64_t handle, std::string text);  // what a Vulkan object is, for the report (nothing unless enabled)
template <class T> void note(T handle, std::string text) { note(reinterpret_cast<uint64_t>(handle), std::move(text)); }
// Every result of a submit or a wait goes through here; the first VK_ERROR_DEVICE_LOST writes the report to the log. Returns `r`.
VkResult check(VkResult r, const char* where);
inline std::atomic<bool> lost{false};  // the device was lost (set by check)
inline std::atomic<std::string (*)()> trail{nullptr};  // (2026-12-25) the compute batches' marks, read as soon as the loss is seen: later their places are used again (exec342)
void submitted(uint64_t value, const std::source_location& at);  // (submit_lock) journal of the submissions, for the report (nothing unless enabled)
inline std::atomic<void (*)()> before_submit{nullptr};  // gpuva::apply_changes: the title's mapping changes go on the queue before the work that needs them
inline std::atomic<void (*)()> uploads_first{nullptr};  // (2026-12-26) compute.cpp: textures that wait to be uploaded go on the queue before the work that may read them
// (2026-12-24, speed) How far the one queue has come: with GDK_START_EARLY_MS every submission signals the next value of a timeline semaphore.
VkSemaphore progress();       // null: not wanted, or not to be had
uint64_t next_progress();     // (submit_lock) the value of the submission about to be made
bool queue_idle();            // everything submitted has finished (false when progress() is null)
double start_early_ms();      // GDK_START_EARLY_MS=<ms>; 0: off
// (2026-12-25) GDK_GPU_TIMELINE: called with what went to the queue ('s' work, 'g' a mapping change, 'q' a picture) and when the call began and returned (performance counter).
inline std::atomic<void (*)(char, int64_t, int64_t)> on_queue{nullptr};
struct QueueCall {
  char kind;
  void (*tell)(char, int64_t, int64_t) = on_queue.load(std::memory_order_relaxed);
  int64_t from = tell ? now() : 0;
  static int64_t now();
  ~QueueCall() { if (tell) tell(kind, from, now()); }
};
// (2026-12-26) The chip's time, all of it. The stamps of dispatches and draws leave some 200 of the 687 ms of a picture of the prison cell without a name (exec346). For 10 of every 30 s each
// submission gets a stamp in front and one behind, in command buffers made once (+3 us a submission), and a line says what the time went to: work by kind, what of it no piece's own stamps cover
// (copies between dispatches, counts and mesh programs ahead of draws), and what lies between submissions: nothing was there yet, or it was sent and had not begun. A stamp is read when progress()
// has passed it, so GDK_START_EARLY_MS has to be on. GDK_QUEUE_ACCOUNT=0: off, 2: without the pauses.
struct QueueWork { char kind = 'o'; uint64_t submitted = 0, begin = 0, end = 0; };       // a submission, in the chip's ticks: 'c' dispatches, 'b' draws, 'u' uploads, 'p' a picture, 'o' others
struct TimedPiece { char kind = 'c'; uint32_t what = 0; uint64_t begin = 0, end = 0; };  // with stamps of its own: 'c' a dispatch or a set of them (what: its program), 'b' the draws of a batch
struct QueueAccount {
  static constexpr double kShortUs = 50;
  struct Kind { uint32_t n = 0; double ms = 0, timed = 0, ahead = 0; };
  struct Gap { uint32_t n = 0; double ms = 0; };
  struct Between { uint32_t n = 0; double late_ms = 0, handed_ms = 0; };
  double span_ms = 0, late_ms = 0, handed_ms = 0, short_ms = 0;
  uint32_t late = 0, shorts = 0;
  std::map<char, Kind> kinds;
  std::map<uint32_t, Gap> gaps;                      // inside batches of dispatches, by the program behind the gap (~0: the batch's end)
  std::map<std::pair<char, char>, Between> between;  // from one submission to the next
  std::vector<double> waits_us;                      // sent and not begun: each, the shortest first
};
QueueAccount account_of(std::vector<QueueWork> work, std::vector<TimedPiece> pieces, double us_a_tick);
std::string text_of(const QueueAccount& a);
void timed_piece(char kind, uint32_t what, uint64_t begin, uint64_t end);  // compute.cpp: a piece's own stamps, when they are read
const VkSubmitInfo* stamped(const VkSubmitInfo* si, uint64_t value, const std::source_location& at);  // (submit_lock) `si`, with stamps around it when it is time for them
QueueAccount take_account(bool again = false);  // (submit_lock) what was measured so far; `again`: and measures from now on
// (2026-12-27, speed) What lies between two submissions costs the chip 30 to 40 us, also when the second one has long been there; between two command buffers of one submission it is 2 to 5 (T/agent52/prices.md).
// The prison cell had 244 submissions a picture. While the chip has two more to do before it, a batch the recording thread sends is therefore held, and goes together with those behind it in one: at most
// GDK_JOIN_BATCHES (4; 0 or 1: each by itself, as before) or 60 ms of dispatches. The same commands in the same order, between two of them a barrier for everything and the processor, as the end of a
// submission is one. Held work goes at once when the chip has only one submission left, when somebody waits (wanted), when 200 us bring nothing new, and before anything else on the queue: another
// submission, a change of the page table, a picture. Each batch keeps its fence and its value of progress(). Only with the recording thread (it looks after what is held) and GDK_START_EARLY_MS.
struct Join { double ms = 0; VkResult* result = nullptr; };  // estimated; where to say so if it does not reach the queue after all (its fence is signalled then, too)
struct JoinStats { uint64_t held = 0, sent = 0; };           // batches that came this way, submissions they became
VkResult submit_joined(VkQueue q, const VkSubmitInfo* si, VkFence f, const Join& j, const std::source_location& at = std::source_location::current());  // (submit_lock)
VkResult let_go();                       // (submit_lock) what is held goes to the queue
// (2026-12-29) A marker, what a Signal's value and the processor's own stores wait for, was an empty submission with a fence: some 60 a picture of the film, 27 us each of the recording thread, and each sent off what
// was held, so that 12,200 batches of ten seconds went in 7,200 submissions. The queue's timeline says the same without one: all that was given before is over when it has come to the last value given out. What is held stays
// held then, if it is short (kRideMs): the value comes with it. Only with GDK_MARKER_VALUES=1 (compute.h, marker_by_value): 1,920 short batches of the self-test went in 674 submissions instead of 1,920, in 119 ms instead of 134 the first time, 122 instead of 125 the second.
// The value comes a little ahead of the fences of batches that went together (they are sent behind the work): what waits for those waits a little longer, never too short.
uint64_t marker_value();                 // (submit_lock) 0: there is no timeline
bool wait_progress(uint64_t value);      // until it has come there; false: the device is lost
inline std::atomic<uint64_t> markers_alone{0}, markers_rode{0}, markers_sent{0};  // since the log's last line: nothing was held; it stayed held; it was too long, and went
void tend(double idle_us);               // (the recording thread, without locks) idle_us: so long nothing has come
void went(uint64_t value);               // (submit_lock) that submission is on the queue
void force_joins(int batches);           // the self-test; -1: as the environment says
JoinStats join_stats();
inline std::atomic<bool> holding{false}, asked_for{false};
inline void wanted() { if (holding.load(std::memory_order_relaxed)) asked_for.store(true, std::memory_order_release); }  // whoever is about to wait for a batch
inline VkResult submit(VkQueue q, uint32_t n, const VkSubmitInfo* si, VkFence f, const std::source_location& at = std::source_location::current()) {
  if (const auto up = uploads_first.load(std::memory_order_acquire)) up();
  if (const auto first = before_submit.load(std::memory_order_acquire)) first();
  if (holding.load(std::memory_order_relaxed)) let_go();
  const VkSemaphore s = n == 1 && !si->pNext && !si->signalSemaphoreCount ? progress() : VK_NULL_HANDLE;
  const QueueCall call{'s'};
  if (!s) return submitted(0, at), check(vkQueueSubmit(q, n, si, f), "submit");
  const uint64_t v = next_progress();
  submitted(v, at);
  VkTimelineSemaphoreSubmitInfo ti{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
  ti.signalSemaphoreValueCount = 1, ti.pSignalSemaphoreValues = &v;
  VkSubmitInfo with = *stamped(si, v, at);
  with.pNext = &ti, with.signalSemaphoreCount = 1, with.pSignalSemaphores = &s;
  const VkResult r = check(vkQueueSubmit(q, 1, &with, f), "submit");
  if (r == VK_SUCCESS) went(v);
  return r;
}
inline VkResult wait_idle(VkQueue q) { const hitches::Scope time_of(hitches::chip); if (holding.load(std::memory_order_relaxed)) let_go(); return check(vkQueueWaitIdle(q), "queue wait"); }
inline VkResult wait_fences(VkDevice d, uint32_t n, const VkFence* f, VkBool32 all, uint64_t ns) { const hitches::Scope time_of(hitches::chip); return check(vkWaitForFences(d, n, f, all, ns), "fence wait"); }
uint64_t address();  // of the reported fault (0: none)
std::string object(uint64_t handle);  // its address range and what it is
std::string describe(uint64_t gpu_address);  // the objects at / next to an address, live and freed
std::string windows();  // the 4 GiB windows of the address space in use: what kinds of objects lie in each

}  // namespace gdk::hle::vkhost::fault
