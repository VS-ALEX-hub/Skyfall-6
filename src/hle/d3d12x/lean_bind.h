#pragma once
// (2026-12-23, speed) What dispatches (lean_exec.inl) and draws (lean_draw.inl) share in binding the descriptors of a program's lean form
// (lifter/gfx10_lean.inl): the memory and the facts (LeanFacts) behind each descriptor, samplers, the words the host adds to the user registers.
#include "hle/d3d12x/compute_images.h"
#include "hle/vkhost/compute.h"
#include "lifter/gfx10_exec.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gdk::hle::d3d12x {

constexpr uint64_t kBufferCap = 256ull << 20;  // of one buffer, made visible to the GPU (2026-12-23: was 64 MiB; exec271 names one of 174 MiB)
struct LeanRange { uint64_t base = 0, bytes = 0; };  // of title memory

// The buffer a V# names (false: not one, or an S#, which is 4 dwords too): inside the title-memory window, not empty.
inline bool vsharp_range(const uint32_t* w, uint64_t& base, uint64_t& bytes) {
  if ((w[3] >> 30) != 0 || !w[2]) return false;
  base = uint64_t(w[0]) | (uint64_t(w[1] & 0xFFFF) << 32);
  const uint32_t stride = (w[1] >> 16) & 0x3FFF;
  bytes = stride && ((w[3] >> 28) & 3) != 3 ? uint64_t(w[2]) * stride : uint64_t(w[2]);
  // (2026-12-25) A structured buffer given by its address alone (a root view) is one of 0xffffffff records: the compiler writes the V#, and the size is nobody's.
  // With a stride that is far over 4 GiB, and such buffers were taken for nonsense and read as zeros: the inputs of the ray-tracing tree builder among them.
  if (w[2] == 0xFFFFFFFFu && base < (1ull << 40)) bytes = std::min({bytes, 1ull << 32, (1ull << 40) - base});
  return base >= 0x10000 && bytes && bytes <= (1ull << 32) && base + bytes <= (1ull << 40);
}
// (2026-12-24) Bit 12 of an image row's flags: the component order its T# asks for (DST_SEL) is what the host's view of `format` gives as it is, the format having
// no further components (a red one reads r, 0, 0, 1). The program then needs no variant of its own for it: 430 of 1,999 known ones differed in nothing else.
inline constexpr uint32_t kRowUsualOrder = 1u << 12;
// (2026-12-26) Bit 13: the row's host image begins with the T#'s BASE_LEVEL (a title texture), and its scale in bits 16 to 31 is against that level: an instruction counts its texels from
// there. Until then it was against the T#'s level 0, and loads from a streamed texture that begins at level 3 went to an eighth of their coordinates.
inline constexpr uint32_t kRowFromBase = 1u << 13;
// (2026-12-28, play_like.h) Bit 14: the image is smaller than its T# only because of GDK_PLAY_TEXTURES (off by default). Programs that sample it need no form of their own.
inline constexpr uint32_t kRowSmaller = 1u << 14;
inline uint32_t lean_row_level(const uint32_t* t, uint32_t flags) { return flags & kRowFromBase ? (t[3] >> 12) & 0xFu : level_of(tsharp_key(t)); }
bool lean_usual_order(uint32_t select, uint32_t components);
// Whether a T#'s format holds whole numbers: 1 unsigned, 2 signed (LeanFacts::Image::type).
inline uint8_t tsharp_whole(const uint32_t* t) {
  switch ((t[1] >> 20) & 0x1FF) {
    case 5: case 11: case 18: case 20: case 27: case 54: case 60: case 62: case 69: case 75: return 1;
    case 6: case 12: case 19: case 21: case 28: case 55: case 61: case 63: case 70: case 76: return 2;
    default: return 0;
  }
}
uint32_t lean_row_order(const uint32_t* t, VkFormat format);  // the bit, or 0
// (2026-12-26) The title writes packed light as whole numbers (R32_UINT) and samples it as R9G9B9E5. Flat surfaces have had a view with the floats since 2026-12-22; of volumes there was only one with the whole
// numbers, and a sample of those is zero: the air in the distance and the light inside clouds were missing in every picture. GDK_3D_AS_FLOATS=0: as before.
bool lean_light_volumes();
// The saved requests of such programs name a sampled volume of whole numbers, which no program can have meant: read as the floats that are asked for now. Counts the volumes; lean_volume_requests: all so far.
uint32_t lean_volume_floats(const lifter::gfx10::DescriptorPlan& plan, lifter::gfx10::LeanFacts& x);
uint32_t lean_volume_requests();
// (2026-12-25) The 2 MiB pieces of title memory that lie whole within `spans`.
template <class Each>
void whole_pieces(std::span<const std::pair<uint64_t, uint64_t>> spans, Each&& each) {
  for (const auto& [a, z] : spans)
    for (uint64_t p = (a + (1ull << 21) - 1) >> 21; (p + 1) << 21 <= z; ++p) each(uint32_t(p));
}
// (2026-12-26, speed) The memory a program's stores can reach, by its plan; false when that is not known: a store whose address only the program finds, or whose bounds are not checked.
bool plan_stores(const lifter::gfx10::DescriptorPlan& plan, const lifter::gfx10::DescriptorValues& val, std::vector<std::pair<uint64_t, uint64_t>>& to);
// Each buffer's memory and facts. `none`: nothing behind it (reads give zero, writes go nowhere), or found at run time.
// (2026-12-27) `aside`: for a thread that only prepares (draws_ahead.inl): nothing is told, and where a buffer has none it is said there, the result is not to be used then. That the first page of
// a buffer given by its address alone is visible to the chip is left to whoever uses the result.
void lean_buffers(const lifter::gfx10::DescriptorPlan& plan, const lifter::gfx10::DescriptorValues& val, const std::function<bool(uint64_t)>& readable,
                  std::vector<LeanRange>& ranges, std::vector<char>& none, std::vector<lifter::gfx10::LeanFacts::Buffer>& need, bool* aside);
void lean_buffers(const lifter::gfx10::DescriptorPlan& plan, const lifter::gfx10::DescriptorValues& val, const std::function<bool(uint64_t)>& readable,
                  std::vector<LeanRange>& ranges, std::vector<char>& none, std::vector<lifter::gfx10::LeanFacts::Buffer>& need);
// The facts of an image from the flags of its row (bind_compute_images' and the draws' tables have the same). Null, or why the row does not serve it.
const char* lean_image(const lifter::gfx10::DescriptorPlan::Image& im, const uint32_t* t, uint32_t flags, bool depth, bool can_sample, bool can_store,
                       lifter::gfx10::LeanFacts::Image& need);
// (2026-12-23) A T# of another shape than the instruction's, as an unset slot of a material has: such an image reads zero, as in the old form, instead of
// sending the whole program there (46 pipelines of exec278; the first of them drawn that way lost the GPU). True: go on without the image.
inline constexpr const char* kLeanOtherShape = "image shape differs from the instruction's";
// LeanFacts::Buffer::rest of a base; `moves`: it is a descriptor table's (DescriptorPlan::Buffer::anywhere). (2026-12-23) The title's constants lie below
// 4 GiB, at another multiple of 16 bytes in every frame: one class for all of them, or a program becomes a new variant whenever one of them happens to be a
// multiple of 64 (360 of the 411 programs exec279 did not find compiled). What lies in the GPU's heaps above keeps its place, and its class.
inline uint8_t lean_rest(uint64_t base, bool moves) { return base & 15 ? 2 : (base & 63) || moves || base >> 32 == 0 ? 1 : 0; }
// The widest class each buffer of a program has needed in any run (programs/lean/classes.txt, written by vk-prebuild from the saved jobs), and asks for from
// the start: the variant looked for is then the one that was compiled between runs. `code`: the program's bytes.
// (2026-12-24) After the buffers: 1 for each image whose surface the host kept smaller than the title's in any run (LeanFacts::Image::scaled); such a variant
// serves full-size surfaces too.
std::vector<uint8_t> lean_known_classes(std::span<const uint8_t> code, size_t buffers, size_t images);
void lean_note_classes(std::span<const uint8_t> code, const lifter::gfx10::LeanFacts& x);
void lean_save_classes();
void lean_raise_classes(lifter::gfx10::LeanFacts& x, std::vector<uint8_t>& widest);  // both become the wider of the two
bool lean_other_shape(const char* no, const lifter::gfx10::DescriptorPlan::Image& im, const uint32_t* t, uint32_t pso, size_t k);
// The samplers' facts; `compared`: the (image, sampler) pairs of every sample with a depth comparison.
void lean_samplers(const lifter::gfx10::DescriptorPlan& plan, const lifter::gfx10::DescriptorValues& val, const std::vector<std::pair<int32_t, int32_t>>& compared,
                   const std::vector<char>& no_image, lifter::gfx10::LeanFacts& need);
std::vector<std::pair<int32_t, int32_t>> lean_compared(const lifter::gfx10::DescriptorPlan& plan);
// (2026-12-26) The samplers of a plan (1 each) through which the program reads nothing but cubes (DIM 3). The chip does not wrap on a cube whatever the S# says, and the title's says
// "repeat". A cube is a 2D array here, its coordinates end half a texel of the first level before the edge: at the smaller levels a repeating sampler mixed in up to half of the opposite
// edge. These samplers clamp. One that also reads other textures stays as it is: they need the repeating. GDK_CUBE_EDGES=0: all as they are.
std::vector<char> lean_cube_samplers(const lifter::gfx10::Program& program, const lifter::gfx10::DescriptorPlan& plan);
// (2026-12-23) Builds beside the game: two threads take what waits, the smallest first. (exec279 started two a frame and forgot the rest until the next: at
// a frame a second the 600 programs it lacked would have taken five minutes.) `large`: one at a time, and only while there is memory for it.
// (2026-12-27) By size. Quick ones (up to GDK_LEAN_BUILD_MAX instructions, 1500) are built whatever the process holds: until now nothing was above 8,400 MiB, and exec367 was above that for its
// whole story, so not one form was built. Middle ones (up to GDK_LEAN_BUILD_MIDDLE, 6000; 0: none) one at a time, with 3 GiB free. Large ones as before. What may not start now stays in line.
// None starts within 400 MiB of the lines at which the run's guard ends it (2.5 GiB of free memory, 10,000 MiB held: 240 below the limit of the process's job), nor within what such a build takes. That
// is measured in the run itself: what the process holds more after a build, on average, and the most a helper process of the driver took.
enum class BuildSize : uint8_t { quick, middle, large };
BuildSize lean_build_size(size_t instructions);
size_t lean_quick_most();  // GDK_LEAN_BUILD_MAX
struct BuildRoom { uint64_t free_mib = ~0ull, private_mib = 0, left_mib = ~0ull; };  // the machine's free memory, what the process holds, what its job lets it take beside that
struct BuildCost { uint32_t n = 0; int64_t grew_mib = 0; uint64_t helper_mib = 0; };  // of one size: builds, what the process held more after all of them, the largest helper
uint64_t lean_build_need(BuildSize size, size_t instructions, const BuildCost& c);  // MiB: measured and a quarter more; an estimate before the fourth
bool lean_may_build(BuildSize size, uint64_t need_mib, bool busy, const BuildRoom& r);  // `busy`: a middle or large one is being built
void lean_test_room(const BuildRoom* r);  // (tests) this instead of what is measured; null: measured
void lean_build_later(size_t instructions, bool large, std::function<void()> build);
size_t lean_builds_waiting();
// (2026-12-27) A build that failed for want of memory, or in the driver, is asked for again: after 30 s, then twice as long each time, at most 10 minutes. True: now. Never for a program the
// emitter does not take ("lean form: ..."): that answer stays the same.
bool lean_ask_again(uint64_t& at, uint32_t& tries, std::string_view error, uint64_t now);
// (2026-12-27) A dispatch or draw asked for a form that is not there. Every 30 s one line: how many pipelines, what waits, and which lost most (`threads`: that did not run, where known).
void lean_missed(bool draw, uint32_t pso, size_t instructions, uint64_t threads, std::string_view why);
std::string lean_missed_line(uint64_t now);  // empty: not yet, or nothing is missing
// Whether a variant's text serves these facts. A descriptor that is empty this time fits any; so does the comparison of a sampler whose images are all empty
// (`compared`, `plan`).
bool lean_fits(const lifter::gfx10::LeanFacts& v, const lifter::gfx10::LeanFacts& need, const std::vector<char>& no_buffer, const std::vector<char>& no_image,
               const lifter::gfx10::DescriptorPlan& plan, const std::vector<std::pair<int32_t, int32_t>>& compared,
               const lifter::gfx10::DescriptorValues* val = nullptr);
// (2026-12-24) For a variant about to be asked for: images sampled with a depth comparison get the form that serves every state of them. `seen`: the facts of
// the program's other variants.
void lean_settle(lifter::gfx10::LeanFacts& need, const lifter::gfx10::DescriptorPlan& plan, const lifter::gfx10::DescriptorValues& val,
                 const std::vector<std::pair<int32_t, int32_t>>& compared, const std::vector<char>& no_image, const std::vector<const lifter::gfx10::LeanFacts*>& seen);
// (2026-12-23) programs/lean/variants.bin: every variant the saved jobs ask for, by its program (lean_code_key), or a draw's programs and state (its job without
// the facts); written by vk-prebuild. A run whose first dispatch or draw finds some slots empty takes one of them that fits instead of asking for a variant of
// its own: a third of the 278 variants exec283 lacked of programs it knew were compiled already, with those slots filled.
using LeanFactsPair = std::array<lifter::gfx10::LeanFacts, 2>;  // vertex and pixel; or the first alone
std::string lean_code_key(std::span<const uint8_t> code);
const std::vector<LeanFactsPair>& lean_known_variants(const std::string& key);
void lean_save_variants(const std::map<std::string, std::vector<LeanFactsPair>>& of, bool draws);  // each kind replaces its own part
// (2026-12-24) Whether variant `b` serves wherever `a` was asked for: the same facts but for buffers `a` was made without, wider address classes
// and images that may be smaller. Images have to agree: a job does not tell one that was absent from an ordinary one.
bool lean_covers(const lifter::gfx10::LeanFacts& b, const lifter::gfx10::LeanFacts& a);
// The image facts of a saved job. Written since 2026-12-24 with bit 15 of the order set where the host's view does not give it; jobs from before say no more
// than the T#, whose order the view gave in nearly every case.
uint16_t lean_saved_order(const lifter::gfx10::LeanFacts::Image& x);
uint16_t lean_loaded_order(uint32_t saved);
// (2026-12-26) The facts of a saved request are numbered as the plan lists its descriptors. When a change of the translator lists them in another order the same numbers mean other descriptors: as long as only
// their count was compared, the offline compile built programs of up to 28,000 instructions for the wrong facts, and the next run went without them (52714 and others in exec348: light that comes back from
// walls). So a request says what its facts are of: a mark for each buffer, image and sampler, in order: the place of the first instruction that uses it, and its kind in the low byte.
std::vector<uint32_t> lean_plan_marks(const lifter::gfx10::DescriptorPlan& plan);
void lean_put_marks(std::vector<uint8_t>& request, const std::vector<uint32_t>& marks);                       // at its end
bool lean_take_marks(std::span<const uint8_t> request, size_t& at, std::vector<uint32_t>& marks);              // from `at` on; nothing there: none
enum class LeanFit { same, moved, older };  // as today's plan has them; put where today's plan has them; not to be told
// Puts a request's facts in the order of `plan`. Without marks (a request from before) they have to be possible for the descriptors they stand at. GDK_REQUEST_MARKS=0: only their count is compared.
LeanFit lean_refit(const lifter::gfx10::DescriptorPlan& plan, const std::vector<uint32_t>& marks, lifter::gfx10::LeanFacts& x);
class LeanRefits {  // what became of all requests, for what the offline compile prints
 public:
  void note(std::span<const uint8_t> code, size_t instructions, LeanFit fit);  // any thread
  void print(const char* what);

 private:
  struct Of { std::array<size_t, 3> n{}; size_t instructions = 0; };
  std::mutex m_;
  std::map<std::string, Of> of_;
};
// For a new variant: the newest one's facts where this time there is no descriptor, and what holds for more cases where it costs little.
void lean_widen(lifter::gfx10::LeanFacts& need, const lifter::gfx10::LeanFacts& last, const std::vector<char>& no_buffer, const std::vector<char>& no_image);
// A LeanExtra's value: `base` of its buffer; or its image's T# and row flags (0 when it has no row).
uint32_t lean_extra(const lifter::gfx10::LeanExtra& x, uint64_t base, const uint32_t* t, uint32_t flags);
// What stands in for an image that is not there: the format and bytes of a texel the text reads or writes.
std::pair<VkFormat, uint32_t> lean_empty_format(const lifter::gfx10::DescriptorPlan::Image& im, const lifter::gfx10::LeanFacts::Image& x, bool sampled);
void lean_targets(std::span<const uint32_t> words, std::vector<uint32_t>& pieces, bool stores = true);  // (2026-12-25) the pieces of title memory (address >> 21) named there
void lean_share(uint32_t piece, bool source = false);  // all compute programs may read it; `source`: the tree builder does, while it builds
bool lean_shared(uint32_t piece);
struct LeanOpen;
// (2026-12-26) open_age.inl: a look through the title's own tables of descriptors: which textures stand there. An entry of LeanOpen::open that stood there once and does not any more leaves the list.
struct TitleLook {
  uint64_t number = 0, begun = 0;  // the first is 1; when it began (ms)
  size_t rows = 0, different = 0;  // T#s in the tables
  bool whole = true;               // every table could be read
  std::vector<uint64_t> slots;     // of title_look_key, by open addressing; 0: free
  bool has(uint64_t key) const;
};
uint64_t title_look_key(const uint32_t* t);
std::shared_ptr<const TitleLook> title_look(std::span<const std::pair<uint64_t, uint64_t>> tables, uint64_t number, uint64_t begun, bool (*read)(void*, uint64_t, size_t));
std::vector<std::pair<uint64_t, uint64_t>> title_image_tables();    // d3d12x.cpp: address and bytes of each table of T#s and V#s the GPU sees
bool lean_open_age(LeanOpen& s, const TitleLook& l, uint64_t now);  // true: some left
bool lean_open_age(LeanOpen& s);                                    // ... after the last look, once for each. The caller's lock
// (2026-12-26) The pieces any program was found to store to by a descriptor it looked up itself, and the two behind each (they lie in a ring): its first store to a piece only asked for it and was lost, for each
// program by itself: 30 times in exec360, among them the meshes the first ray trees of the story are made of. Kept from run to run (the title puts the ring in the same place). GDK_OPEN_STORES=0: as before.
void open_store_found(uint32_t piece);
void open_stores_known(LeanOpen& s);  // `s` may store to all of them that are there
bool lean_stores_to(LeanOpen& s, uint32_t piece);  // (2026-12-26) it is about to; false: that was known already
inline uint32_t lean_image_kind(uint32_t dim) { return dim == 2 ? 1u : dim == 5 ? 2u : 0u; }  // instruction DIM -> vkhost image kind (0 2D, 1 3D, 2 2D array)
// (2026-12-26) Programs that take several textures for one thing by numbers that stand together in a record: the far trees (56236, 56239) their coverage, their normal with the brightness, and two differences
// of colour. Without coverage there is no pixel, so the other two were only asked for when the first was there, and read as zeros for one more picture; brightness and differences of zero are the colour (0, g, 0).
// Whoever asks for one texture of a record is given all of it.
struct LeanRecords {
  uint64_t code;                      // the first 16 digits of lean_code_key
  uint32_t table_at, table, heap_at;  // the V# of the records: at `table` of the table user register `table_at` names; the numbers count the T#s from user register `heap_at` on
  uint32_t stride, columns;           // bytes of a record; it begins with so many numbers
};
constexpr uint32_t kLeanRecordsMost = 4096;
const LeanRecords* lean_records(std::span<const uint8_t> code);  // null: not such a program. GDK_TEXTURE_RECORDS=0: none is
// What a program finds at run time (LeanBinding::open_*, open_samplers): what it asked for so far, and the lists it asks through. The caller's lock.
struct LeanOpen {
  // images whose T# the program finds at run time (LeanBinding::open_*)
  bool has_open = false;
  std::vector<std::array<uint32_t, 8>> open;  // the T#s it has asked for so far, oldest first
  vkhost::compute::Buffer want;               // its list of T#s it did not find
  std::array<std::array<uint32_t, 8>, lifter::gfx10::kLeanManyWanted> seen{};  // the list at the last look
  uint32_t open_salt = 0x9E3779B1u, open_dropped = 0;
  std::vector<uint64_t> open_at;              // when each of `open` was asked for last (ms)
  struct Place {  // (2026-12-26) heap_slots.inl
    uint32_t slot = 0, looked = 0;       // the heap's slot that holds it (+ 1), the last index it was looked for in
    uint64_t away = 0;                   // since when no slot has it (ms)
    void* row = nullptr;                 // its RowHint
    uint64_t cleared = ~0ull;
  };
  std::vector<Place> open_place;                                // ... of each of `open`
  std::map<uint32_t, std::pair<uint64_t, uint32_t>> let_go;     // the keys of those that left the list there: when last, how often
  std::set<uint32_t> own;                                       // ... of those that were asked for again right after: they stay
  uint64_t followed_at = 0;
  std::vector<std::array<uint32_t, 8>> fresh;  // (2026-12-26) what the last lean_wanted put into the list
  std::optional<const LeanRecords*> records;   // lean_records, once looked up
  uint32_t open_waited = 0;                   // wishes there was no place for yet
  std::set<uint32_t> lately;                  // the different ones asked for since `told_at` (their keys)
  uint64_t told_at = 0;
  uint32_t told_dropped = 0, told_waited = 0;
  bool many = false;                          // (2026-12-26) it has run in the form with the larger arrays (LeanFacts::many): the list may be as long as those
  bool crowded = false;                       // it asked for more than there were places for: that form is wanted
  std::optional<bool> listed;                 // ... in earlier runs (many_textures.inl)
  uint32_t many_salt = 0x9E3779B1u;           // that table's multiplier
  uint32_t changes = 0;                       // of `open`
  std::unordered_map<uint64_t, uint8_t> aged;          // (2026-12-26) open_age.inl: title_look_key -> 1 it stood in the title's tables at the last look, 2 not at that one, 255 it stays
  std::vector<std::pair<uint64_t, uint64_t>> aged_out;  // ... which left for it lately, and when (ms)
  uint64_t aged_at = 0;                                // ... the look `open` was compared with
  size_t aged_count = 0;                               // ... how long it was then
  const struct LeanManyMade* alike = nullptr;  // the table all draws share while `alike_as` stays: the picture, the textures and surfaces there are, the list
  std::array<uint64_t, 6> alike_as{};
  // buffers whose V# or address the program finds at run time (LeanBinding::open_memory)
  bool has_memory = false;
  bool shares = false;                   // a compute program: it may read what others found (shared_pieces)
  bool asks = false;                     // (2026-12-26) it is to ask for each piece it reads (record_asks): only `pieces` and `stored` are marked in its table
  std::vector<uint32_t> pieces;          // the 2 MiB pieces of title memory it has asked for so far (address >> 21)
  std::vector<uint32_t> stored;          // ... and the ones it stores to, in order
  std::vector<uint64_t> stored_at;       // (2026-12-26) when each of them was named last (ms)
  vkhost::compute::Buffer want_memory;   // its list of the ones it did not find
  mutable std::array<std::vector<uint32_t>, 2> shown_had;  // (2026-12-27, speed) ... and `pieces` and `stored` as they were then
  mutable std::array<uint64_t, 3> shown{};  // (2026-12-26, speed) when all it found was shown to the GPU last: gpuva::changes(), a hash of what it was, the time
  mutable std::shared_ptr<struct WindowsKept> windows;  // (2026-12-26, speed) its last table of windows, and what that was made of (memory_windows.inl)
  uint64_t traced_at = 0;                // (GDK_PIXEL_TRACE)
  uint32_t traces = 0;
};
constexpr size_t kLeanPiecesKept = 1024;
bool lean_open_lists();  // GDK_OPEN_LISTS=0: one queue of T#s whose oldest have the places, as before 2026-12-26 (see lean_open_take)
constexpr size_t kLeanManyListed = 640;  // ... in the form with the larger arrays: two buckets of four to choose from take as many of 1,024 without trying long (two in three multipliers do)
constexpr uint32_t kLeanManyRooms = 1024;  // the rows a draw or dispatch of that form has for its images
constexpr size_t kLeanOpenListed = 96;  // of a list: the table takes no more (lean_open_images)
// Whether lean_wanted has something to do: its list is not made yet, or a program has put something on it (2026-12-26, speed).
inline bool lean_wishes(const LeanOpen& s) { return !s.want.map || static_cast<const volatile uint32_t*>(s.want.map)[0] != 0; }
// Takes up the T#s it asked for; the latest `kept` stay. `now`: in ms, 0: the clock's.
std::string lean_open_table_check(std::array<double, 2>& us);  // (selftest-park) the tables with and without lean_open_fits, and what one of 80 to 96 rows takes; empty: they are the same
void lean_open_offer(LeanOpen& s, std::span<const std::array<uint32_t, 8>> ts, size_t kept);  // (2026-12-26) textures it is known to look for: into the list before it asks
// ---- (2026-12-26) heap_slots.inl: those textures, followed in the title's descriptor heap ----
struct HeapSlots {  // which slot holds which streamed texture's T#
  struct Entry { uint32_t slot = 0, all = 0, alike = 0; };  // + 1; hashes of the T#: of all of it, of all but its levels
  std::vector<Entry> of;                                    // open addressing by `alike`
  uint32_t mask = 0, held = 0, number = 0;                  // of the index
  uint64_t heap = 0, bytes = 0;
  uint32_t find(const uint32_t* t, bool& exact) const;      // the first slot (+ 1) that holds just this T#; else the only one that holds the texture with other levels; 0: none, or several
};
std::shared_ptr<const HeapSlots> heap_slots(uint64_t heap, uint64_t bytes, uint32_t number);
struct LeanFollowed { uint32_t other = 0, left = 0; };  // T#s the title wrote others in the place of; T#s that left the list
constexpr uint64_t kLeanAway = 2000;                    // ms
LeanFollowed lean_follow(LeanOpen& s, const HeapSlots& in, uint64_t now);
void lean_follow(LeanOpen& s, uint64_t heap, uint64_t bytes);  // by the newest index of that heap, before its list is used
void lean_wanted(LeanOpen& s, uint32_t pso, size_t kept, uint64_t now = 0);
// (2026-12-26) After it: the other textures of the records `s.fresh` stands in go into the list, too. `texture`: the T# of a number, false: there is none. How many went.
size_t lean_take_records(LeanOpen& s, const LeanRecords& r, std::span<const uint32_t> records, const std::function<bool(uint32_t, std::array<uint32_t, 8>&)>& texture, size_t kept, uint64_t now = 0);
void lean_wanted_memory(LeanOpen& s, uint32_t pso);        // ... and the pieces of title memory
void lean_trace(LeanOpen& s, uint32_t pso, uint32_t instructions);  // GDK_PIXEL_TRACE: room for the values, and what there is into files
void lean_trace_map(const lifter::gfx10::LeanProgram& p, size_t instructions);  // ... which is which: <store>/trace/<instructions>_<bindings>.txt
// The images its open sites may find: each at the next free place of the array of its shape and number type.
struct LeanOpenView { uint32_t dim = 0; bool integers = false; uint32_t element = 0; VkImageView view = VK_NULL_HANDLE; };
struct LeanRows {  // the rows an image table has: {T# word 0, -, flags, -}, the view to read through (or null), the storage view, the rows of depth surfaces
  const uint32_t* rows = nullptr;
  uint32_t count = 0;
  std::span<const VkImageView> sampled, storage;
  std::span<const uint32_t> depth;
};
using LeanOpenTable = std::array<uint32_t, 4 * (1 + lifter::gfx10::kLeanOpenRows)>;
// (2026-12-27, speed) `kept`: what the T#s of its list came to that have no row in `r`; `images` begins with that list, the newest first, or is the list (lean_many_images).
void lean_open_images(LeanOpen& s, std::span<const std::array<uint32_t, 8>> images, const LeanRows& r, LeanOpenTable& to, std::vector<LeanOpenView>& views, const OpenRows* kept = nullptr);
// (2026-12-26) The same for a program in the form with the larger arrays (LeanFacts::many). Tables are kept by what is in them: all draws of a program whose images came to the same share one.
using LeanManyTable = std::array<uint32_t, 4 * (1 + lifter::gfx10::kLeanManyBuckets + lifter::gfx10::kLeanManyRows)>;
// (2026-12-26, speed) Where a table was written for the GPU: a piece of a draw arena. It stands while the batch being recorded has that arena (arena_stands_locked).
struct TableAt { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceSize offset = 0, size = 0; uint64_t turn = 0; };
struct LeanManyMade { LeanManyTable words; std::vector<LeanOpenView> views; mutable TableAt at{}; };
struct LeanManyTables { std::unordered_map<uint64_t, std::unique_ptr<LeanManyMade>> of; uint64_t cleared = 0; };  // (each user its own, under its lock)
// `seen`: what a T# came to that needs no row of this draw (a title texture known already); `alike`: told whether all of them were such, and the table is the same for every draw.
using LeanSeen = std::function<bool(const std::array<uint32_t, 8>& t, uint32_t& flags, VkImageView& view)>;
const LeanManyMade& lean_many_images(LeanOpen& s, const LeanRows& r, LeanManyTables& kept, const LeanSeen* seen = nullptr, bool* alike = nullptr, const OpenRows* list = nullptr);
bool lean_many_form(const lifter::gfx10::LeanProgram& p);
// Whether the program with this code is to have that form: it ran out of places, in this run or in one before (many_textures.inl). GDK_MANY_TEXTURES=0: none is.
bool lean_many_wanted(LeanOpen& s, std::span<const uint8_t> code);
bool lean_many_listed(std::span<const uint8_t> code);
// The memory windows (kLeanWindows): one onto each 512 MiB of title addresses that has imports or that a program asked for. Fills the table for the
// program's pieces (imported here); `parts`: which 512 MiB each window begins at. Any thread.
using LeanMemoryTable = std::array<uint32_t, 4 * lifter::gfx10::kLeanMemoryAll>;
struct WindowsKept {  // (2026-12-26, speed) a program's last table
  LeanMemoryTable words;
  std::vector<uint32_t> regions;
  uint64_t seen = 0, own = 0;  // the state of what is seen (lean_windows), a hash of the program's own pieces
  bool others = false;
  TableAt at;  // (draws)
};
WindowsKept* lean_windows(const LeanOpen& s, LeanMemoryTable& to, std::vector<uint32_t>& parts, uint32_t pso = 0);  // pso: whose they are, for the log. Returns where `to` is kept (null: nowhere)
// ---- (2026-12-26) memory_windows.inl: which 512 MiB of title memory it has windows for ----
struct MemorySeen {  // pieces of 2 MiB (address >> 21), by the 512 MiB they lie in
  using Bits = std::array<uint32_t, 8>;
  std::vector<Bits> bits = std::vector<Bits>(2048);
  std::vector<uint32_t> in;  // the regions that have any
  void clear();
  void add(uint32_t piece);
};
std::vector<uint32_t> memory_ranked(const MemorySeen& found, const MemorySeen& shown, const std::function<bool(uint32_t)>& bindable);
extern uint64_t g_windows_kept;  // tables that were served again (memory_windows.inl, for its test)
bool memory_regions(const LeanOpen& s, std::span<const uint32_t> ranked, const std::function<bool(uint32_t)>& bindable, std::vector<uint32_t>& out);
void memory_table(const LeanOpen& s, std::span<const uint32_t> regions, const MemorySeen* found, const MemorySeen* shown, LeanMemoryTable& to);
// The samplers found at run time, for all programs together: the table, the samplers' numbers, the list of what is missing. Any thread.
using LeanSamplerTable = std::array<uint32_t, 4 + lifter::gfx10::kLeanSamplerRows>;
VkDescriptorBufferInfo lean_open_samplers(LeanSamplerTable& to, std::vector<VkSampler>& samplers);
// What an empty descriptor is bound to: zeros to read (one image per shape and format), a place of its own for writes. One object per lock.
class LeanEmpties {
 public:
  // `undefined`: takes the images made here, whose first use needs a layout change; none: they are filled with zeros at once.
  const vkhost::compute::Image* image(uint32_t kind, VkFormat format, uint32_t texel_bytes, bool sink, std::vector<VkImage>* undefined);
  const vkhost::compute::Buffer& buffer(bool sink);
 private:
  std::map<std::tuple<uint32_t, int, bool>, vkhost::compute::Image> made_;
  vkhost::compute::Buffer buffers_[2];
};
// Everything one program's bindings are made of, and the descriptors for them (appended to `to`). Null, or why it cannot be bound.
struct LeanBound {
  const lifter::gfx10::DescriptorPlan* plan = nullptr;
  const lifter::gfx10::DescriptorValues* val = nullptr;
  const lifter::gfx10::LeanFacts* facts = nullptr;
  const std::vector<LeanRange>* ranges = nullptr;
  const std::vector<char>* no_image = nullptr;
  const std::vector<char>* cubes = nullptr;      // lean_cube_samplers
  const std::vector<int32_t>* row_of = nullptr;  // plan image -> row
  LeanRows rows;
  const std::vector<LeanOpenView>* views = nullptr;
  const vkhost::compute::Buffer *open_table = nullptr, *memory_table = nullptr, *sampler_table = nullptr;
  const std::vector<uint32_t>* windows = nullptr;
  const std::vector<VkSampler>* samplers = nullptr;
  VkDescriptorBufferInfo sampler_want{};
  const LeanOpen* open = nullptr;
  LeanEmpties* empties = nullptr;
  std::vector<VkImage>* undefined = nullptr;
  VkDescriptorBufferInfo host{};  // (draws) the draw's own words, which the program sees at segment 255
  VkDescriptorBufferInfo mesh_output{};  // a mesh program's slots
  bool imported = false;  // (2026-12-26, speed) its buffers have just been made visible to the GPU (lean_draw_prepare does it for each of them, in the same draw)
};
const char* lean_direct(const lifter::gfx10::LeanProgram& p, const LeanBound& b, std::vector<vkhost::compute::Direct>& to);
constexpr uint32_t kLeanHostSegment = 255;
// The views of the rows' own shape and number type, by row.
void lean_row_views(std::span<const vkhost::compute::ArrayElement> elements, const uint32_t* rows, uint32_t count, std::vector<VkImageView>& sampled, std::vector<VkImageView>& storage);
VkSampler lean_sampler(const std::array<uint32_t, 4>& w, bool compare, bool cube = false);  // cube: clamped to the edge; else an S# as it is (no bias, no anisotropy). Any thread.
bool lean_import(uint64_t a, uint64_t n, bool stores = true);                                // makes title memory visible to the GPU: whether all of it is; `stores` false: for reading only (gpuva::ensure). Any thread.
std::vector<vkhost::compute::Binding> lean_bindings(const lifter::gfx10::LeanProgram& p);
void lean_carry_over(std::vector<std::pair<uintmax_t, std::filesystem::path>>& files, const std::function<bool(const std::filesystem::path&)>& at_hand);

}  // namespace gdk::hle::d3d12x
