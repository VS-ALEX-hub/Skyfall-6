// AcpHal.dll: the console audio coprocessor HAL (Subsystem 4), as a SILENT coprocessor.
//
// What this is: the memory and the control surface the title needs to initialise its audio, with
// no audio processing behind it. The APU heap is host memory with 32-bit APU addresses that map
// back exactly; the SHAPE context arrays are allocated with the GDK strides; the IAcpHal object
// connects and accepts commands but never posts a message (no SHAPE / XMA work runs, so nothing
// completes and nothing is heard). It is not an emulation of the audio hardware.
//
// Why not "no device": the title has no working path without the coprocessor. With the three
// entry points failing (HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED)), ApuCreateHeap's failure
// led to the title's own int3 (g6.exe+0x43ad94e). With the generic stub (0 and unset outputs) it
// cleared 350 x 64 bytes of XMA contexts at a null pointer (g6.exe+0x43aec94).
//
// Facts used (signatures and layouts of the public GDK reference as recorded in Leonida's
// runtime/shims/acphal.cpp and docs/audio_hal_exe_calls.md; read for facts, no code taken):
//   AcpHalCreate(IAcpHal**); IAcpHal slots 0 Connect(commands, messages), 1 Disconnect,
//   2 SubmitCommand(cmd, id, frame, config*, notification), 3 PopMessage(out*) -> count,
//   4 GetNumMessages() -> count, 5 Release.
//   SHAPE_CONTEXTS (120 bytes): six UINT32 counts (SRC, EQ/Comp, FiltVol, DMA, XMA, PCM), six
//   array pointers from +0x18 (XMA at +0x38), six 64-bit APU addresses from +0x48; strides 32,
//   352, 32, 16, 64 and 32 bytes.
//   ApuCreateHeap(cached bytes, non-cached bytes); ApuAlloc(void** va, UINT32* apu, size,
//   alignment, flags), flags 2 = non-cached; ApuFree(va); ApuIsVirtualAddressValid(va, alignment);
//   ApuMapVirtualAddress(va) -> UINT32; ApuMapApuAddress(UINT32) -> va.
// The title's own calls agree: AcpHalAllocateShapeContexts with 350 XMA contexts (count at
// +0x10, array read at +0x38), Connect(0x1000, 0x1000), SubmitCommand(2, 0xf0f0f0f0,
// 0xffffffff, config, 0), ApuCreateHeap(_, 0x226e00).

#include "hle/shim_registry.h"
#include "common/log.h"
#include "hle/acphal/xma.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace gdk::hle::acphal {
std::string peek_hex(uint64_t p, size_t n);  // audio_trace.cpp
namespace {

// One reserved range holds every APU-visible allocation: the cached heap, the non-cached heap,
// then the SHAPE context arrays. APU address = kApuBase + offset in the range.
constexpr uint32_t kApuBase = 0x40000000u;
constexpr uint64_t kContextBytes = 64ull << 20;  // room for the SHAPE context arrays after the heaps
uint64_t g_range_bytes = 0;  // reserved at ApuCreateHeap: the two heaps plus kContextBytes

struct Heap {
  uint64_t start = 0, size = 0, used = 0;  // offsets in the range
};
std::mutex g_lock;
uint8_t* g_range = nullptr;
uint64_t g_range_used = 0;  // bytes handed to heaps / context arrays
Heap g_cached, g_noncached;
bool g_heap_created = false;
// M25-E audit: the XMA context array the title asked for (count, base), for the context census.
uint32_t g_xma_count = 0;
uint8_t* g_xma_array = nullptr;

bool ensure_range(uint64_t bytes = kContextBytes) {
  if (g_range) return true;
  if (bytes >= (4ull << 30) - kApuBase) return false;  // APU addresses are 32-bit
  // (2026-12-26, memory) Reserved here; carve() commits what is handed out (all of it was, the 64 MiB for contexts as well). The system notes which pages are written: heap_written().
  g_range = static_cast<uint8_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE));
  if (!g_range) g_range = static_cast<uint8_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_READWRITE));
  if (g_range) g_range_bytes = bytes;
  return g_range != nullptr;
}
uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
// Carves `bytes` (64 KiB aligned) out of the range; UINT64_MAX when full.
uint64_t carve(uint64_t bytes) {
  const uint64_t at = align_up(g_range_used, 65536);
  if (at + bytes > g_range_bytes || (bytes && !VirtualAlloc(g_range + at, bytes, MEM_COMMIT, PAGE_READWRITE))) return UINT64_MAX;
  g_range_used = at + bytes;
  return at;
}
bool in_range(const void* p) {
  const auto a = reinterpret_cast<uintptr_t>(p), b = reinterpret_cast<uintptr_t>(g_range);
  return g_range && a >= b && a < b + g_range_used;
}

struct ShapeContexts {
  uint32_t count[6];   // SRC, EQ/Comp, FiltVol, DMA, XMA, PCM
  void* array[6];      // +0x18
  uint64_t apu[6];     // +0x48
};
static_assert(sizeof(ShapeContexts) == 120 && offsetof(ShapeContexts, array) + 4 * 8 == 0x38);
constexpr uint32_t kStride[6] = {32, 352, 32, 16, 64, 32};

// ---- IAcpHal -------------------------------------------------------------------------------
struct AcpHal;
struct AcpHalVtbl {
  HRESULT(WINAPI* connect)(AcpHal*, uint32_t, uint32_t);
  HRESULT(WINAPI* disconnect)(AcpHal*);
  HRESULT(WINAPI* submit)(AcpHal*, uint32_t, uint64_t, uint32_t, const void*, uint32_t);
  uint32_t(WINAPI* pop_message)(AcpHal*, void*);
  uint32_t(WINAPI* num_messages)(AcpHal*);
  HRESULT(WINAPI* release)(AcpHal*);
};
// 2026-12-07, opt-in GDK_ACP_ACK=1: the coprocessor's command / message protocol, every command
// completing at once (no SHAPE / XMA processing yet). Behavioural facts (the private reference
// emulator's notes, read for facts only; no code taken): a message is {u32 kind, u32 dropped, u32
// usec, u8 data[16]} (28 bytes, packed); SubmitCommand 2 / 3 add / remove kinds from the registered
// mask (word 0 of the command data); command 1 loads a flowgraph and completes with message 0x02
// (data: the flowgraph word, word 1); any command with a non-zero id is acknowledged with message
// 0x10 (data: command u32, id u64, frame u32, frames of 128 samples at 48 kHz = 375 per second);
// a non-zero notification is the APU address of a u32 set to 1; Disconnect posts 0x80. Only
// registered kinds are queued; a full queue drops and counts the loss in the next message.
bool acp_ack_on() {
  static const bool on = [] { const char* v = std::getenv("GDK_ACP_ACK"); return !(v && *v == '0'); }();  // default on since 2026-12-08
  return on;
}
#pragma pack(push, 1)
struct AcpMessage {
  uint32_t kind, dropped, usec;
  uint8_t data[16];
};
#pragma pack(pop)
static_assert(sizeof(AcpMessage) == 28);
constexpr uint32_t kLoadFlowgraph = 1, kRegisterMessages = 2, kUnregisterMessages = 3;
constexpr uint32_t kMsgFlowgraphCompleted = 0x02, kMsgCommandCompleted = 0x10, kMsgDisconnected = 0x80;
struct AcpHal {
  const AcpHalVtbl* vtbl;
  bool connected = false;
  std::mutex lock;
  uint32_t mask = 0, capacity = 0, dropped = 0;
  std::deque<AcpMessage> messages;
  std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
  uint64_t usec() const { return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - since).count()); }
  void post(uint32_t kind, const void* data, size_t n) {  // caller holds lock
    if (!(mask & kind)) return;
    if (messages.size() >= capacity) {
      ++dropped;
      return;
    }
    AcpMessage m{kind, dropped, uint32_t(usec()), {}};
    dropped = 0;
    std::memcpy(m.data, data, std::min(n, sizeof m.data));
    messages.push_back(m);
  }
};
void* apu_to_host(uint32_t apu);
HRESULT WINAPI hal_connect(AcpHal* h, uint32_t commands, uint32_t messages) {
  log::info("acphal: IAcpHal::Connect({} commands, {} messages): {}", commands, messages,
            acp_ack_on() ? "commands complete at once and are acknowledged (GDK_ACP_ACK=1); no SHAPE / XMA processing yet"
                         : "silent coprocessor (no audio is processed)");
  if (commands == 0) return E_INVALIDARG;
  std::lock_guard g(h->lock);
  h->connected = true, h->capacity = messages;
  return S_OK;
}
HRESULT WINAPI hal_disconnect(AcpHal* h) {
  std::lock_guard g(h->lock);
  if (acp_ack_on()) {
    if (!h->connected) return E_FAIL;
    h->post(kMsgDisconnected, nullptr, 0);
  }
  h->connected = false;
  return S_OK;
}
// M25-E audit: the command, its config bytes, and a census of the XMA contexts (how many the title
// has filled, and the first two non-zero ones) for the first 32 submits, then at powers of two.
HRESULT WINAPI hal_submit(AcpHal* h, uint32_t cmd, uint64_t id, uint32_t frame, const void* config, uint32_t notification) {
  if (acp_ack_on()) {
    uint32_t w[2] = {};
    if (config) std::memcpy(w, config, sizeof w);  // the command data starts with these words (title memory)
    std::lock_guard g(h->lock);
    if (cmd == kRegisterMessages) h->mask |= w[0];
    else if (cmd == kUnregisterMessages) h->mask &= ~w[0];
    else if (cmd == kLoadFlowgraph) h->post(kMsgFlowgraphCompleted, &w[1], 4);
    else xma::command(cmd, static_cast<const uint32_t*>(config), 16);  // GDK_XMA_DECODE: XMA enable / disable / read
    if (id) {
      uint8_t done[16];
      const uint32_t fr = uint32_t(h->usec() * 375 / 1000000);
      std::memcpy(done, &cmd, 4), std::memcpy(done + 4, &id, 8), std::memcpy(done + 12, &fr, 4);
      h->post(kMsgCommandCompleted, done, sizeof done);
    }
    if (notification)
      if (void* p = apu_to_host(notification)) *static_cast<volatile uint32_t*>(p) = 1;
  }
  static std::atomic<uint32_t> logged{0};
  static std::atomic<uint32_t> per_cmd[16];
  if (cmd < 16) ++per_cmd[cmd];
  const uint32_t n = ++logged;
  if (n <= 32 || (n & (n - 1)) == 0) {
    std::string census;
    if (g_xma_array && g_xma_count) {
      uint32_t filled = 0;
      std::string first;
      for (uint32_t k = 0; k < g_xma_count; ++k) {
        const uint8_t* c = g_xma_array + size_t(k) * 64;
        bool nz = false;
        for (int i = 0; i < 64 && !nz; ++i) nz = c[i] != 0;
        if (!nz) continue;
        if (++filled <= 2) first += std::format("\n    XMA context #{}: {}", k, peek_hex(uint64_t(uintptr_t(c)), 64));
      }
      census = std::format("; XMA contexts filled {} of {}{}", filled, g_xma_count, first);
    }
    std::string counts;
    for (uint32_t k = 0; k < 16; ++k)
      if (per_cmd[k]) counts += std::format(" cmd{}x{}", k, per_cmd[k].load());
    log::info("acphal: IAcpHal::SubmitCommand #{} (cmd {}, id 0x{:x}, frame 0x{:x}, config {}, notification 0x{:x}): accepted, not executed; so far{}"
              "\n    config: {}{}",
              n, cmd, id, frame, config, notification, counts, peek_hex(uint64_t(uintptr_t(config)), 64), census);
  }
  return S_OK;
}
// M26 audit: whether (and how often) the title polls the coprocessor's messages; none is ever posted.
void note_poll(const char* what, std::atomic<uint64_t>& n) {
  static const auto t0 = std::chrono::steady_clock::now();
  const uint64_t k = ++n;
  if (k <= 4 || (k & (k - 1)) == 0) {
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    log::info("acphal: IAcpHal::{} call #{} ({:.1f} s after the first poll; {:.1f} calls/s) -> 0 (no messages)", what, k, s, s > 0 ? double(k) / s : 0.0);
  }
}
std::atomic<uint64_t> g_pops{0}, g_nums{0};
uint32_t WINAPI hal_pop_message(AcpHal* h, void* out) {
  if (acp_ack_on()) {
    std::lock_guard g(h->lock);
    static std::atomic<uint64_t> pops{0};
    const uint64_t k = ++pops;
    if (h->messages.empty()) {
      if (k <= 4 || (k & (k - 1)) == 0) log::info("acphal: PopMessage call #{} -> none queued", k);
      return 0;
    }
    const AcpMessage m = h->messages.front();
    h->messages.pop_front();
    if (out) std::memcpy(out, &m, sizeof m);
    static std::atomic<uint32_t> told{0};
    if (++told <= 16) log::info("acphal: PopMessage call #{} -> kind 0x{:x} (dropped {}, usec {})", k, m.kind, m.dropped, m.usec);
    return 1;
  }
  note_poll("PopMessage", g_pops);
  return 0;
}
uint32_t WINAPI hal_num_messages(AcpHal* h) {
  if (acp_ack_on()) {
    std::lock_guard g(h->lock);
    return uint32_t(h->messages.size());
  }
  note_poll("GetNumMessages", g_nums);
  return 0;
}
HRESULT WINAPI hal_release(AcpHal* h) {
  delete h;
  return S_OK;
}
const AcpHalVtbl kHalVtbl = {&hal_connect, &hal_disconnect, &hal_submit, &hal_pop_message, &hal_num_messages, &hal_release};

// ---- exports -------------------------------------------------------------------------------
HRESULT WINAPI AcpHalCreate(void** out) {
  if (!out) return E_POINTER;
  *out = new AcpHal{&kHalVtbl};
  log::info("acphal: AcpHalCreate -> {} (silent coprocessor)", *out);
  return S_OK;
}

HRESULT WINAPI AcpHalAllocateShapeContexts(ShapeContexts* c) {
  if (!c) return E_POINTER;
  log::info("acphal: AcpHalAllocateShapeContexts(SRC {}, EQ/Comp {}, FiltVol {}, DMA {}, XMA {}, PCM {})", c->count[0], c->count[1],
            c->count[2], c->count[3], c->count[4], c->count[5]);
  std::lock_guard g(g_lock);
  if (!ensure_range()) return E_OUTOFMEMORY;
  for (int k = 0; k < 6; ++k) {
    c->array[k] = nullptr, c->apu[k] = 0;
    if (!c->count[k]) continue;
    const uint64_t bytes = uint64_t(c->count[k]) * kStride[k], at = carve(bytes);
    if (at == UINT64_MAX) return E_OUTOFMEMORY;
    std::memset(g_range + at, 0, bytes);
    c->array[k] = g_range + at;
    c->apu[k] = kApuBase + at;
  }
  g_xma_count = c->count[4], g_xma_array = static_cast<uint8_t*>(c->array[4]);  // M25-E audit
  xma::set_contexts(g_xma_array, g_xma_count);
  return S_OK;
}
HRESULT WINAPI AcpHalReleaseShapeContexts(void*) { return S_OK; }  // the range is kept for the process

HRESULT WINAPI ApuCreateHeap(uint32_t cached, uint32_t noncached) {
  log::info("acphal: ApuCreateHeap(cached {} bytes, non-cached {} bytes)", cached, noncached);
  std::lock_guard g(g_lock);
  if (g_heap_created) return E_FAIL;
  if (!ensure_range(align_up(cached, 65536) + align_up(noncached, 65536) + kContextBytes)) {
    log::error("acphal: ApuCreateHeap: cannot reserve the APU range");
    return E_OUTOFMEMORY;
  }
  const uint64_t c = carve(align_up(cached, 65536)), n = carve(align_up(noncached, 65536));
  if (c == UINT64_MAX || n == UINT64_MAX) return E_OUTOFMEMORY;
  g_cached = {c, cached, 0}, g_noncached = {n, noncached, 0};
  g_heap_created = true;
  return S_OK;
}
HRESULT WINAPI ApuAlloc(void** va, uint32_t* apu, uint32_t size, uint32_t alignment, uint32_t flags) {
  if (!va) return E_POINTER;
  *va = nullptr;
  if (apu) *apu = 0;
  if (size == 0) return E_INVALIDARG;
  if (alignment == 0) alignment = 1;
  if (alignment & (alignment - 1)) return E_INVALIDARG;
  std::lock_guard g(g_lock);
  Heap& h = flags == 2 ? g_noncached : g_cached;
  if (!g_heap_created) return E_FAIL;
  const uint64_t at = align_up(h.used, alignment);
  if (at + size > h.size) return E_OUTOFMEMORY;  // a bump heap: ApuFree does not return space
  h.used = at + size;
  *va = g_range + h.start + at;
  if (apu) *apu = kApuBase + uint32_t(h.start + at);
  static std::atomic<uint32_t> allocs{0};
  if (const uint32_t n = ++allocs; n <= 48 || (n & (n - 1)) == 0)  // M25-E audit
    log::info("acphal: ApuAlloc #{}: {} bytes, alignment {}, flags {} ({}) -> va {} apu 0x{:x}", n, size, alignment, flags,
              flags == 2 ? "non-cached" : "cached", *va, apu ? *apu : 0u);
  return S_OK;
}
void WINAPI ApuFree(void*) {}
BOOL WINAPI ApuIsVirtualAddressValid(const void* va, uint32_t alignment) {
  std::lock_guard g(g_lock);
  if (!in_range(va)) return FALSE;
  if (alignment == 0) alignment = 1;
  return ((reinterpret_cast<uintptr_t>(va) - reinterpret_cast<uintptr_t>(g_range)) & (alignment - 1)) == 0;
}
uint32_t WINAPI ApuMapVirtualAddress(const void* va) {
  std::lock_guard g(g_lock);
  return in_range(va) ? kApuBase + uint32_t(reinterpret_cast<const uint8_t*>(va) - g_range) : 0u;
}
void* WINAPI ApuMapApuAddress(uint32_t apu) {
  std::lock_guard g(g_lock);
  if (!g_range || apu < kApuBase || apu - kApuBase >= g_range_used) return nullptr;
  return g_range + (apu - kApuBase);
}

void* apu_to_host(uint32_t apu) { return ApuMapApuAddress(apu); }

}  // namespace

GDK_HLE_REGISTER {
  r.add_export("acphal.dll", "AcpHalCreate", &AcpHalCreate);
  r.add_export("acphal.dll", "AcpHalAllocateShapeContexts", &AcpHalAllocateShapeContexts);
  r.add_export("acphal.dll", "AcpHalReleaseShapeContexts", &AcpHalReleaseShapeContexts);
  r.add_export("acphal.dll", "ApuCreateHeap", &ApuCreateHeap);
  r.add_export("acphal.dll", "ApuAlloc", &ApuAlloc);
  r.add_export("acphal.dll", "ApuFree", &ApuFree);
  r.add_export("acphal.dll", "ApuIsVirtualAddressValid", &ApuIsVirtualAddressValid);
  r.add_export("acphal.dll", "ApuMapVirtualAddress", &ApuMapVirtualAddress);
  r.add_export("acphal.dll", "ApuMapApuAddress", &ApuMapApuAddress);
};

void* apu_address_to_host(uint32_t apu) { return ApuMapApuAddress(apu); }

// (2026-12-26, memory) Of the title's audio memory: what was handed out, and how much of that anybody has ever written to.
std::pair<uint64_t, uint64_t> heap_written() {
  std::lock_guard lock(g_lock);
  if (!g_range || !g_range_used) return {0, 0};
  std::vector<void*> pages(size_t(g_range_used / 4096) + 1);
  ULONG_PTR n = pages.size();
  DWORD size = 4096;
  if (GetWriteWatch(0, g_range, size_t(g_range_used), pages.data(), &n, &size)) return {g_range_used, ~0ull};  // (not kept)
  return {g_range_used, uint64_t(n) * size};
}
}  // namespace gdk::hle::acphal
