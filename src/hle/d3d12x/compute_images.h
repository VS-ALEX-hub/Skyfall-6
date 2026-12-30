// (2026-12-16) Compute dispatches that use images: their T#s bound to the host images the graphics replay keeps
// (composed surfaces, title textures), and compute outputs made host images that later draws sample. Shared by
// d3d12x.cpp (the image registry, under g_compose_lock) and replay.cpp (the compute executor).
#pragma once
#include <filesystem>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "hle/vkhost/compute.h"

namespace gdk::hle::d3d12x {

// (2026-12-23) Mip levels of the surfaces the GPU writes. Such a surface has its whole chain on the host, and each smaller level is a surface of its own
// to the replay, with the key "address | level << 8": a surface's address has zeros there (4 KiB aligned at least). The descriptor writer puts the level
// into the same bits of a T#, the low four of its word 0, so that the programs, which find an image by word 0, tell the levels apart too. Before, every
// level was level 0 on the host: a pyramid's small levels landed on the corner of the full size, and readers of a small one got the full
// one (95 pairs of surface and level in exec273). Keys with a low bit set are the replay's own stand-ins.
constexpr uint32_t level_of(uint64_t key) { return key & 0xFF ? 0u : uint32_t(key >> 8) & 0xFu; }
constexpr uint64_t surface_of(uint64_t key) { return key & 0xFF ? key : key & ~0xF00ull; }
constexpr uint64_t tsharp_key(const uint32_t* t) { return (uint64_t(t[0]) | uint64_t(t[1] & 0xFF) << 32) << 8; }  // the level included
// The address in a T#: without the level the descriptor writer put there (recognised by the T#'s own BASE_LEVEL).
constexpr uint64_t tsharp_address(const uint32_t* t) {
  const uint32_t level = (t[3] >> 12) & 0xFu;
  return level && (t[0] & 0xFu) == level ? tsharp_key(t) & ~0xF00ull : tsharp_key(t);
}

struct ComputeImages {
  std::vector<vkhost::compute::ArrayElement> elements;  // storage / sampled image arrays and the sampler palette
  std::vector<uint32_t> rows;                           // the T# table: {T# word 0, storage index, flags, sampled index} per image
  uint32_t count = 0;                                   // rows in use (g_tex_count)
  std::vector<uint32_t> depth_rows;                     // (2026-12-23) rows whose view is a depth aspect (the host can sample it with a comparison)
  std::vector<VkImage> undefined;                       // images used for the first time (moved to GENERAL before the dispatch)
  struct DepthCopy {                                    // (2026-12-22) depth-target slices copied into a depth array before the dispatch
    const vkhost::compute::Image* src;
    const vkhost::compute::Image* dst;
    uint32_t layer;
    bool first_use;
    // (2026-12-26, speed) The array's place among the arrays, and the state of the slice that is copied: for depth_layers_copied.
    uint64_t place = 0;
    VkImage slice = VK_NULL_HANDLE;
    uint32_t parks = 0;
    uint64_t written = 0;
  };
  std::vector<DepthCopy> depth_copies;
  struct DepthClear {  // (2026-12-22) a title clear of a depth target that no draw has carried out yet: done before the copies / the dispatch
    uint64_t address;
    const vkhost::compute::Image* image;
    bool depth, stencil;
    float depth_value;
    uint32_t stencil_value;
  };
  std::vector<DepthClear> depth_clears;
  struct DepthStore {  // (2026-12-24) a depth target (or its stencil plane) the program writes: a stand-in image, filled before the dispatch and copied back after it
    const vkhost::compute::Image* depth;
    const vkhost::compute::Image* color;
    const vkhost::compute::Buffer* buffer;
    bool stencil;
    bool* defined;  // the stand-in has been used before
    uint32_t layer = 0;  // of the stand-in (a depth array: one entry per slice)
  };
  std::vector<DepthStore> depth_stores;
  std::vector<uint64_t> written;                        // (2026-12-25) surfaces it stores to, the slices of a depth array each by its own address
  std::vector<uint64_t> slices;                         // (2026-12-26) of the depth arrays it reads, where another address than the T#'s: draws into them come after it (pending_compute_names)
  uint32_t unbound = 0;                                 // T#s on title resources with no host image (the dispatch is refused)
  uint32_t ignored = 0;                                 // T#s on no title resource (not descriptors the program can use: read 0)
  std::string notes;                                    // what was bound, for the log
};

// (2026-12-26, speed) What the rows of one list of T#s were made of: enough to tell later whether bind_compute_images would come to the same again (compute_images_hold). The pointers are
// d3d12x.cpp's own (SeenRow, ComposeTarget, DepthTarget).
struct ImagesKept {
  bool whole = false;  // every T# of the list came to something that can be asked again
  uint64_t present = ~0ull, surfaces = 0, replaced = 0, dropped = 0, cleared = 0;  // when all of it was last seen to stand
  struct Row { void* row; uint64_t serial; };  // of a title texture, or of a T# without an image
  struct Asked { uint32_t w = 0, h = 0; bool sure = false, make = false, half = false, settles = false; };  // (2026-12-26) of a depth buffer: the size and kind the T# meant (bind_compute_images' depth_target)
  struct Target { uint64_t key; const void* of; VkImage image; uint32_t parks; Asked asked{}; };
  struct Array { uint64_t place; const vkhost::compute::Image* array; VkImage image; };
  struct Layer { uint32_t array, slice, layer; };  // numbers in `arrays` and `depth`
  std::vector<Row> rows;
  std::vector<Target> colour, depth;
  std::vector<Array> arrays;  // depth arrays: copies, filled from their slices when those have changed
  struct Texel { uint64_t at; VkImage image; VkImageView view; };
  std::vector<Texel> texels;  // (2026-12-29) the title's volumes of one texel: that is compared with its memory at every use, as title_texture_locked does
  std::vector<Layer> layers;
  std::vector<std::pair<uint64_t, uint64_t>> described;  // the title's resource at an address, where the row hangs on it (title_description)
  std::vector<const void*> read;                         // the title textures' images (replay::note_read_image)
  std::vector<uint32_t> title;                           // (2026-12-27) word 0 of the T#s that came to those: nobody but the title writes them
  bool draws_first = false;                              // it names surfaces: what was drawn goes to the queue before the dispatch
};
// Whether all of it stands as it did. Then what bind_compute_images gave holds for this dispatch too: the draws were sent first, the surfaces count as used, and `out` has the layers to be
// copied (nothing else). The dispatch's title textures are for the caller to note (`read`).
bool compute_images_hold(ImagesKept& kept, ComputeImages& out);
struct RowHint { void* row = nullptr; uint64_t cleared = ~0ull; };  // where the row kept for a T# was: d3d12x.cpp's own (SeenRow)
// (2026-12-27, speed) What the textures a program finds at run time came to, by their places in its list (LeanOpen::open: up to 640). While the title streams, one of them is another in nearly every picture,
// and every set of images of the program (LeanImages) had the whole list in it: 240 sets a picture were worked out anew in the film of exec379, 600 to 900 us each for the longest lists, 33 of the 90 ms a
// picture the dispatches take the replaying thread. Now a set has only the program's own images and those of the list that have no row to be kept (surfaces, and what is met for the first time); the
// others are asked here, all of them in one go, and only when something has changed. GDK_DISPATCH_COST=0: all in one set, as before.
struct OpenRows {
  static constexpr uint32_t kApart = ~0u;
  std::vector<uint32_t> flags;     // as in ComputeImages::rows; kApart: it has no row that is kept, and goes with the program's own T#s
  std::vector<VkImageView> views;  // what it is read through; null: nothing is there
  std::vector<uint32_t> apart;     // the places of those that are
  uint64_t key = 0, names = 0;     // of all of it: the same again, the same tables; of the T#s alone
  uint64_t version = ~0ull, cleared = ~0ull, present = ~0ull, surfaces = 0, replaced = 0, layers = 0, dropped = 0;  // when all of it was last seen to stand
  uint64_t asked = 0, looked = 0, entries = 0;  // for the log
};
// `hints`: that of place k lies `stride` bytes behind that of place k - 1. `version`: another one whenever the list changes.
void open_rows_now(std::span<const std::array<uint32_t, 8>> open, RowHint* hints, size_t stride, uint64_t version, OpenRows& r);
void depth_layers_copied(const ComputeImages& images);  // out.depth_copies are recorded

// Time stamp ticks bind_compute_images spent on sending the pending draws first and on title textures (g_compose_lock): told by lean_tally.
struct BindTicks {
  uint64_t draws = 0, title = 0, layers = 0, layers_spared = 0;  // (2026-12-26) and layers of depth arrays: copied, not copied again
  uint32_t clears = 0, sizes = 0;                                // (2026-12-26) of depth buffers of kept sets: clears handed to the dispatch, sizes put back
  std::array<uint32_t, 6> fell{};                                // (2026-12-26) why kept sets of images did not hold: all rows forgotten, a title texture, a resource, a surface, a depth buffer, an array
};
BindTicks& bind_ticks();

// Binds `tsharps` (the dispatch's 8-dword image descriptors) for pipeline `pso_id`. `writes`: the program stores to
// images, so a T# on a title resource with no host image yet gets one (its DXGI format's host format). Flushes the
// pending draw batch first when a composed surface is involved (queue order). False with `why` when nothing can be
// bound in a way the program could use.
// `bindless`: the program also reads T#s the tables do not name (the bindless heap, a register offset): every host surface
// the table has room for is added by key (most recently used first), so a runtime-chosen T# finds its image.
// `required`: the first `required` T#s are the dispatch's own (an unbindable one on a real resource refuses it); later ones
// (the bindless heap's UAV surfaces) are optional: bound while rows last, skipped otherwise.
void depth_clears_done(const ComputeImages& images);  // the clears are recorded: the next draw into those targets loads them
// `hints` (2026-12-26, speed): of the last of the T#s, as many as there are: where the row kept for it was, taken and given back. The pointer is d3d12x.cpp's own (SeenRow).
bool bind_compute_images(uint32_t pso_id, const std::vector<std::array<uint32_t, 8>>& tsharps, bool writes, bool bindless, ComputeImages& out,
                         std::string& why, size_t required = SIZE_MAX, std::span<const char> stores = {}, uint32_t room = 0,  // stores: which T#s the program writes, where that is known
                         ImagesKept* kept = nullptr,  // (2026-12-26) takes what the rows were made of
                         std::span<RowHint> hints = {});
// (2026-12-22) GDK_FRAME_CAPTURE_WRITES=1, while a frame is captured: after each image-writing dispatch, what it changed (d3d12x.cpp)
// (2026-12-23) vk-compute-lab's comparison of two forms of a program: every host surface filled with a pattern that depends on `seed` only; the
// surfaces' texels.
struct LabSurface {
  uint64_t key = 0;
  VkFormat format = VK_FORMAT_UNDEFINED;
  uint32_t width = 0, height = 0, depth = 1, texel_bytes = 0;
  std::vector<uint8_t> texels;
};
void lab_fill_surfaces(uint32_t seed);
std::vector<LabSurface> lab_read_surfaces();
bool lab_write_surface(uint64_t key, std::span<const uint8_t> texels);
// (2026-12-26) What the host holds of a surface or depth target, which title memory has nothing of (record_inputs.inl; depth: 32-bit floats, then the stencil bytes).
struct SurfacePart {
  uint64_t key = 0;
  bool depth = false;
  uint32_t width = 0, height = 0, slices = 1;
  VkFormat format = VK_FORMAT_UNDEFINED;
  std::vector<uint8_t> contents;
};
void finish_draws();  // every draw recorded so far is over: what they wrote into buffers stands in title memory
std::vector<SurfacePart> surface_parts(uint64_t address, uint64_t bytes, std::span<const VkImage> undefined, uint64_t& depth);
bool lab_restore_surface(uint64_t key, bool depth, std::span<const uint8_t> contents);
void lab_note_stencil(uint64_t stencil, uint64_t depth);
bool capture_watching();
bool capture_running();                 // (2026-12-25) any frame capture, whatever it was asked to look at
uint32_t captures_begun();              // how many there were, the running one included
std::filesystem::path capture_folder(); // of the running or the last one
namespace replay { void capture_programs(); }  // from now on, one of GDK_CAPTURE_PROGRAMS a frame, until each was seen (240 frames at most)
void capture_note_buffers(uint32_t pso_id, const uint32_t* groups, std::span<const std::pair<uint64_t, uint64_t>> writable);  // (2026-12-24) the same for buffers
void capture_note_writes(uint32_t pso_id, const uint32_t* groups, const std::vector<std::array<uint32_t, 8>>& tsharps, size_t required);
void capture_note_refusal(uint32_t pso_id, const uint32_t* groups, const std::string& why);  // and each dispatch that did not run
// over the whole run: the image-writing programs that name the surface at `base`, fewest surfaces first (a table's producer names few),
// as " pso:ran/refused/names[:last refusal]"; "" when none does (replay.cpp)
std::string surface_users(uint64_t base, size_t most);
// True when the surface at `base` was last written by a compute dispatch (a draw sampling it submits compute first).
bool compute_written_surface(uint64_t base);

}  // namespace gdk::hle::d3d12x
