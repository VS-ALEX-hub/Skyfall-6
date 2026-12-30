#pragma once
// (2026-12-26, speed) The recording thread. GDK_RECORD_THREAD=1: on; =2: in turns of 32 pictures with and without it, the log compares them; unset or 0: off.
//
// The thread that replays the title's lists decides what is drawn and dispatched; this one turns that into Vulkan commands and hands them to the queue. In exec346's cell the commands of a
// draw took 17 to 21 us of the replaying thread and those of a dispatch 10 to 15; with the submissions 100 to 130 ms of a picture's 660, while 6.5 of the 8 processors had nothing to do.
//
// The rules (tests: selftest_vk.cpp, "recording thread"):
// 1. There is one line for everything: draws, dispatches, markers and the submissions of all of them. The order of the calls is the order of the commands and the order on the queue.
// 2. An item runs once: on the recording thread, or at once on the caller's when that is off. The same code both ways.
// 3. An item copies what it needs (handles, sizes, descriptors). It names no object of the caller's but the batch it is for, which lets go of nothing before its items have run, and pipelines,
//    which live as long as the process.
// 4. drain() first, BEFORE submit_lock() is taken, belongs to whoever sends something to the queue himself (presents, copies for the processor, uploads into images in use), takes title memory
//    away from the GPU, or needs what was recorded.
// 5. The recording thread waits for nobody but holders of submit_lock() and of the small locks inside compute.cpp, gpuva.cpp (g_bind_lock), fault.cpp and the log. So reach(), drain() and
//    post() may be called with any other lock held (the replay's, compute.cpp's g_lock, gpuva's), and never with one of those.
// 6. An image, view, buffer or arena is free once the batch or ticket that names it is over, as before; "over" now has "recorded and sent" in it (Batch::over, ComputeBatch::ticket_done).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

namespace gdk::hle::vkhost::recorder {

enum class Kind : uint8_t { draw, dispatch, other, send, count };  // send: a submission; it wakes the thread at once
enum class Why : uint8_t { present, read_back, upload, memory, old_form, whole_batch, let_go, draw_batch, compute_batch, marker, asked, count };  // for the log: who had to wait

bool on();    // what is given now goes to the recording thread
bool used();  // it may do so in this run (GDK_RECORD_THREAD=2 switches between two pictures)
bool here();  // this is the recording thread
bool gone();  // the process ends and the system has stopped it: nothing given is recorded any more
// Whether the item of that number (post's result; 0: it ran at once) has run; reach() waits for it, drain() for everything given so far by any thread.
bool passed(uint64_t item);
constexpr double kLookUs = 200;  // who waits looks for so long before he sleeps (beside the title's threads a sleeper may be late by milliseconds: ComputeBatch's wait_fence)
void reach(uint64_t item, Why why, double look_us = kLookUs);
void drain(Why why);
bool sending();  // a submission was given and is not on the queue yet: the GPU has work although the queue looks idle
void not_recorded(uint32_t pso, const char* what, const std::string& why);  // something was left out: the log's line, and the count for the ten-second line
void note_set(uint64_t taken, uint64_t written);                             // (the recording thread) processor cycles of a descriptor set
struct Totals { uint64_t items = 0, waits = 0, left_out = 0; };
Totals totals();                   // since the start
void turn(uint64_t present);       // GDK_RECORD_THREAD=2 (present.cpp)
bool presents_in_line();           // GDK_PRESENT_IN_LINE: the submissions of a present (lay_over, present::show) are items like others
void force_presents(int way);      // the self-test; -1: as the environment says
void force(int way);               // the self-tests: 1 on, 0 off, -1 as the environment says
enum class Fail : uint8_t { none, set, queue };  // the self-tests: the next descriptor set, the next submission is to fail
void fail_next(Fail what);
bool fails(Fail what);             // whether this is it

namespace detail {
void* open(size_t bytes, Kind kind, void (*run)(void*));  // room for an item, the line held until close(); null: do it at once
uint64_t close();
constexpr size_t round(size_t n) { return (n + 15) & ~size_t(15); }
template <class T> std::span<const T> put(std::byte*& to, std::span<const T> from) {
  std::byte* const at = to;
  if (!from.empty()) std::memcpy(at, from.data(), from.size_bytes());
  to += round(from.size_bytes());
  return {reinterpret_cast<const T*>(at), from.size()};
}
}  // namespace detail

// Runs `f` in its turn. `more`: lists that are copied with it and handed to it (std::span<const T>...).
template <class F, class... T>
uint64_t post(Kind kind, F&& f, std::span<const T>... more) {
  using G = std::decay_t<F>;
  static_assert((std::is_trivially_copyable_v<T> && ...));
  static_assert(alignof(G) <= 16 && ((alignof(T) <= 16) && ...));
  struct Held {
    G f;
    std::tuple<std::span<const T>...> more;
  };
  void* const at = detail::open(detail::round(sizeof(Held)) + (detail::round(more.size_bytes()) + ... + size_t(0)), kind, [](void* p) {
    Held* const h = std::launder(static_cast<Held*>(p));
    struct Gone { Held* h; ~Gone() { h->~Held(); } } gone{h};
    std::apply(h->f, h->more);
  });
  if (!at) {
    f(more...);
    return 0;
  }
  std::byte* to = static_cast<std::byte*>(at) + detail::round(sizeof(Held));
  new (at) Held{std::forward<F>(f), std::tuple<std::span<const T>...>{detail::put(to, more)...}};  // (in braces: one after the other)
  return detail::close();
}

}  // namespace gdk::hle::vkhost::recorder
