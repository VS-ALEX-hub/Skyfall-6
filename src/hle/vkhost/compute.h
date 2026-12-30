#pragma once
// Vulkan compute on the host device (docs/vulkan-backend.md, M2): pipelines from SPIR-V, buffers,
// and timed dispatches on the shared queue. Used by the lifter's Vulkan test runner now and by the
// d3d12x command-list replay later. Requires vkhost::init().

#include <vulkan/vulkan.h>

#include "hle/vkhost/levels.h"

#include <cstdint>
#include <array>
#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <filesystem>
#include <functional>
#include <vector>

namespace gdk::hle::vkhost::compute {

// Images and samplers are arrays (`count` elements, partially bound: only the elements a dispatch
// names are written), update-after-bind (Iris Xe allows 16 storage images and 64 samplers per stage
// otherwise; FSR's sampler palette alone has 600).
enum class BindingType : uint32_t { storage_buffer, uniform_buffer, storage_image, sampled_image, sampler };
struct Binding {
  uint32_t binding;
  BindingType type;
  uint32_t count = 1;
};
static_assert(sizeof(Binding) == 12);  // no padding: its bytes are part of the pipeline store's key

struct Pipeline {
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  std::vector<Binding> bindings;
  uint32_t push_bytes = 0;
  double create_ms = 0;  // CPU time vkCreateComputePipelines took
  bool update_after_bind = false;  // the set layout has a sampler binding (update-after-bind pool)
  bool plain = false;              // (2026-12-23) graphics: each binding is one descriptor of its own (as kPlainSets), given by Batch::direct
  bool late = false;               // (2026-12-25) kPlainSets, but its arrays of images are update-after-bind (create())
  uint32_t cs_bytes = 0;           // compute: the program's SPIR-V size (the first cost estimate, unknown_group_ms)
  uint32_t ps_bytes = 0;           // graphics: the pixel program's SPIR-V size (Batch::draw slices instanced draws of heavy ones)
  bool vs_atomics = false;         // graphics: a vertex-side program with atomics (its work must not be repeated per screen tile)
  bool stores = true;              // (2026-12-26) graphics: one of its programs writes buffers or images; its draws run neither beside the one ahead nor beside the next (Batch::stamps)
  bool notes_only = false;         // (2026-12-27)... but only our own lists of descriptors that are missing, in no order and with atomics: nothing of the title's (Batch::stamp_wanted)
  mutable std::atomic<uint32_t> free_run{0};  // graphics: draws since one was measured (Batch::stamp_wanted)
  // (2026-12-22) graphics: measured GPU ms per instance and megapixel of scissor (0: not measured yet); shared with batches in flight
  std::shared_ptr<std::atomic<float>> cost = std::make_shared<std::atomic<float>>(0.0f);
  // (2026-12-26) The time of its longest whole draw of late, in ms. `cost` times the instances misjudges a program whose instances are small: the title's depth-of-field composite
  // draws one tile of 16 x 16 an instance, up to 3,645; half a millisecond for one of them made "2,000 ms" for all, and it was left out of many pictures: the blur came and went.
  std::shared_ptr<std::atomic<float>> longest = std::make_shared<std::atomic<float>>(0.0f);
  bool stencil_reference = false;  // (2026-12-16) graphics: VK_DYNAMIC_STATE_STENCIL_REFERENCE is dynamic (a stencil test)
  VkExtent2D rate{0, 0};           // (2026-12-27, play mode) graphics: how many pixels its pixel program runs once for in a large target (dynamic); 0: one, as ever
  bool rated = false;              // (2026-12-29) made with a rate, of whatever size: this chip counts no samples for it (Batch::see)
  VkCullModeFlags cull = VK_CULL_MODE_NONE;           // (2026-12-24) graphics: what it was made with; dynamic (Batch::raster), unless GDK_DYNAMIC_CULL=0
  VkFrontFace front = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  std::string stats;  // GDK_VK_PIPELINE_STATS=1: the driver's statistics per executable
  bool idle = false;  // (2026-12-26) no batch of the last seconds has it: it goes at once, not after 30 s
  uint32_t code_bytes = 0;  // (2026-12-26) of its file in the store. The driver holds that much in its heap and again as machine code in graphics memory; destroyed, the heap's part comes back at once
  ~Pipeline();
};

// A compute pipeline from SPIR-V (set 0 = `bindings`, push constants of `push_bytes`).
// required_subgroup: 0 = the driver's choice, else that size with full subgroups (compute only).
// (2026-12-22) GPU ms per group assumed for a program not measured yet, by its size: 0.2 up to 32 KB of SPIR-V, then in proportion up to 8.
// exec251 lost the GPU to the first dispatches of 1,445- and 1,690-instruction programs, over 1,000 groups to a slice at a flat 0.2.
double unknown_group_ms(uint32_t cs_bytes);
// (2026-12-23) kPlainSets in required_subgroup: every binding is one descriptor, images and samplers too, written anew for each dispatch
// (ComputeBatch::add_direct): an ordinary descriptor set, no update-after-bind arrays (at most 16 storage images). Arrays of images may
// have elements without a descriptor.
inline constexpr uint32_t kPlainSets = 0x80000000u;
// (2026-12-25) Part of the store's key of a kPlainSets program that declares more resources than an ordinary set may have (maxPerStageResources, 200 here): create() makes its
// arrays of images update-after-bind, which do not count, and adds this by itself. Without it the Intel driver numbered the resources through, and its numbers 252 to 255 have a
// meaning of their own (bindless, no surface, shared memory): the large lighting programs, 255 resources, stored their results at 0x800000000000 + 4 * pixel, where the machine
// code of all programs is, and never in their buffer. That lost the GPU in exec325 to exec343 (tools/vk_limit_probe shows it with a program of one line).
inline constexpr uint32_t kLateArrays = 0x40000000u;
inline std::string (*g_describe_code)(const void*) = nullptr;  // names an address of code for the log (the test programs have no loader)
std::unique_ptr<Pipeline> create(std::span<const uint32_t> spirv, const char* entry, std::vector<Binding> bindings, uint32_t push_bytes,
                                 uint32_t required_subgroup, std::string* error);

// A host-visible, coherent buffer (the UMA heap; the CPU reads and writes it directly).
struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* map = nullptr;
  VkDeviceSize size = 0;
  VkDeviceSize offset = 0;
  VkDeviceAddress address = 0;
  bool owned = true;
  VkDeviceSize held = 0;  // bytes allocated for it (held_memory)
  Buffer() = default;
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
  Buffer(Buffer&& o) noexcept;
  Buffer& operator=(Buffer&& o) noexcept;
  ~Buffer();
};
Buffer make_buffer(VkDeviceSize size, bool device_address = false, bool cached = false);  // cached (2026-12-26): for what the host reads
// (2026-12-27) The buffers of up to 32 KiB lie in blocks of 1 MiB (GDK_SMALL_BUFFERS): how many, what is taken of them, and how many places rest. rest_ms (the self-tests): places given back rest
// for one ms less than that from now on; ~0: for the usual 30 s; 0: nothing changes.
struct SmallCount { size_t blocks = 0, kib = 0, resting = 0; };
SmallCount small_buffer_count(uint64_t rest_ms = 0);
// Non-owning view of an existing VkBuffer range (for sparse title GPUVA segments).
Buffer view_buffer(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size);

// A device image for storage and sampling, kept in VK_IMAGE_LAYOUT_GENERAL. kind: 0 2D, 1 3D,
// 2 2D array (`depth` = slices). `view` covers the whole image (2D, 3D or 2D array).
struct Image {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  uint32_t width = 0, height = 0, depth = 1, kind = 0, texel_bytes = 0;
  // 2026-12-08: block-compressed formats (BC1-7): 4, and texel_bytes is the bytes of one 4x4 block;
  // such images are sampled only (no storage usage).
  uint32_t block = 1;
  // sRGB colour targets (make_color_target_srgb): the same RGBA8 texels through an R8G8B8A8_SRGB
  // view, used as the colour attachment (the hardware encodes linear -> sRGB, blending in linear)
  // and for sRGB sampling (decodes). `view` stays the UNORM view (storage, raw texel access).
  VkImageView srgb_view = VK_NULL_HANDLE;
  bool render_srgb = false;
  VkDeviceSize held = 0;  // bytes allocated for it (held_memory)
  bool depth_aspect = false;  // (2026-12-16) a depth image (make_depth_image): depth attachment, depth-aspect barriers
  uint64_t alloc_bytes = 0;   // (2026-12-16) the device allocation size (VkMemoryRequirements), where recorded
  VkFormat format = VK_FORMAT_UNDEFINED;  // of `view`
  // (2026-12-23) Mip levels: the VkImage has `levels` of them and this object is number `level` (0 unless make_level_alias made it), whose size
  // `width` and `height` are. An alias owns its views only: the surface it was made from owns the image and must outlive it.
  uint32_t levels = 1, level = 0;
  bool alias = false;
  bool mapped = false;  // `view` applies a component mapping (make_image's `swizzle`)
  // (2026-12-26) Its memory is a part of a block it shares with other images (make_image's `shared`; ImageBlock in compute.cpp); `memory` is null then.
  struct Part {
    void* block = nullptr;
    uint32_t page = 0, pages = 0;
  } part;
  VkImageView attachment_view() const { return render_srgb ? srgb_view : view; }
  // (2026-12-22) Further views of this image (a depth aspect, a swizzle), made once per key and destroyed with it. They used to live in maps
  // keyed by VkImage: a new image that got a freed one's handle was then sampled through a view of freed memory.
  template <class Make>
  VkImageView extra_view(uint64_t key, Make&& make) const {
    for (const auto& [k, v] : extra_views)
      if (k == key) return v;
    const VkImageView v = make();
    if (v) extra_views.push_back({key, v});
    return v;
  }
  mutable std::vector<std::pair<uint64_t, VkImageView>> extra_views;
  Image() = default;
  Image(const Image&) = delete;
  Image& operator=(const Image&) = delete;
  Image(Image&& o) noexcept;
  Image& operator=(Image&& o) noexcept;
  ~Image();
  size_t bytes() const { return size_t((width + block - 1) / block) * ((height + block - 1) / block) * depth * texel_bytes; }
};
// (2026-12-16) a D32_SFLOAT_S8_UINT depth-stencil target (depth and stencil attachment), for the title's depth-stencil views.
// (2026-12-26) `half`: D16_UNORM without a stencil, as the title's shadow maps are. Image::format tells the two apart (undefined: the former).
Image make_depth_image(uint32_t width, uint32_t height, std::string* error, bool half = false);
inline bool half_depth(const Image& im) { return im.format == VK_FORMAT_D16_UNORM; }
bool half_depth_supported();  // the chip draws into it, samples it filtered, and programs can write R16_UNORM, which stands in for it
// (2026-12-23) Our own graphics memory by kind, "buffers 1,204 (512 MiB), images 310 (900 MiB)" (imported title memory is gpuva's).
std::string held_memory();
struct HeldNow { uint64_t buffers = 0, images = 0; };  // (2026-12-28) the same in bytes
HeldNow held_now();
// (2026-12-22) a depth-aspect-only 2D view of a depth image (make_depth_image), for sampling (a draw reading a shadow map)
VkImageView make_depth_view(const Image& im, bool as_array = false);  // `as_array`: a 2D array of one layer
VkImageView make_stencil_view(const Image& im);  // (2026-12-22) the stencil aspect, read as an unsigned integer in .r
// (2026-12-22) a layered depth image (D32S8, `layers` 2D slices) sampled through a depth-aspect 2D-array view: the copy target for
// a depth array (shadow cascades) that compute dispatches read (ComputeBatch::add_depth_layer_copy)
Image make_depth_array_image(uint32_t width, uint32_t height, uint32_t layers, std::string* error, bool half = false);  // `half`: of 16-bit ones, as the slices are
// (2026-12-16) a graphics pipeline's depth state: a depth attachment of `format` (VK_FORMAT_UNDEFINED: none), test / write / compare.
struct DepthState {
  VkFormat format = VK_FORMAT_UNDEFINED;
  bool test = false, write = false;
  uint8_t coarse = 0;  // (2026-12-24) the pixel program runs once for 1: 2 x 1, 2: 1 x 2, 3: 2 x 2 pixels (GDK_COARSE_LIGHT); in what was padding: the store's keys stay. 4: as each draw says (Pipeline::rate)
  VkCompareOp op = VK_COMPARE_OP_ALWAYS;
  bool stencil = false;  // stencil test (the reference is dynamic: Batch::draw's stencil_ref)
  VkStencilOpState front{}, back{};
};
// (2026-12-28) The title's lighting: rectangles over the whole picture into its light (half floats, a second target at most), each pixel lit by the one draw whose number stands in a depth buffer of its own.
inline constexpr bool light_state(const DepthState& d, VkFormat color, size_t extra) { return d.test && !d.write && d.op == VK_COMPARE_OP_EQUAL && color == VK_FORMAT_R16G16B16A16_SFLOAT && extra <= 1; }
// `swizzle` (optional): the view's component mapping (2026-12-08: a T#'s destination select).
// `levels` (2026-12-26): so many mip levels, all of them behind `view`, for upload_levels; more than one: a picture that is only sampled (no storage usage).
// `shared` (2026-12-26): its memory may lie in a block with others' (textures that come and go by the hundred).
Image make_image(VkFormat format, uint32_t width, uint32_t height, uint32_t depth, uint32_t kind, uint32_t texel_bytes,
                 std::string* error, const VkComponentMapping* swizzle = nullptr, uint32_t levels = 1, bool shared = false);
// An extra 2D view of `im` in its own format with a component mapping (2026-12-09: a composed R8
// surface sampled through a T# whose destination select routes R into the channel the shader reads).
// The caller owns the view (destroy_view).
// (2026-12-23) `levels`: the image's own level and up to that many - 1 smaller ones after it (sampled with a LOD).
VkImageView make_view(const Image& im, VkFormat format, const VkComponentMapping& mapping, uint32_t levels = 1);
// (2026-12-23) Level `level` (from 1) of a 2D colour surface as a surface of its own. Empty when there is no such level.
Image make_level_alias(const Image& surface, uint32_t level);
// (2026-12-26, speed) An image nothing names any more, for another texture of its format, size and levels: its views go, and it gets the one make_image would have given it. False: an upload into it is
// still on its way, or there was no view: not to be used.
bool view_again(Image& im, const VkComponentMapping* swizzle);
uint32_t full_chain(uint32_t width, uint32_t height);  // how many levels a surface of this size can have
// Tightly packed texels (x fastest, then y, then z / slice), bytes() long. download() waits for the GPU. (2026-12-26) An upload goes to the queue right before the next work does
// (fault::uploads_first), together with the others since the last one. `fresh`: nothing on the GPU names the image yet, so its upload need not wait for the work before it.
bool upload(const Image& im, std::span<const uint8_t> texels, std::string* error, bool fresh = false);
// (2026-12-26) The packed size of one level of an image made with several, where it lies in the texels of all of them (each begins at a multiple of 16 bytes; `level` = im.levels:
// behind the last), and the upload of all at once.
size_t level_bytes(const Image& im, uint32_t level);
size_t level_offset(const Image& im, uint32_t level);
bool upload_levels(const Image& im, std::span<const uint8_t> texels, std::string* error, bool fresh = false);
// upload() with its steps timed (ms): staging allocation, host copy into it, submit + wait.
struct UploadTiming {
  double alloc_ms = 0, copy_ms = 0, submit_ms = 0;
};
bool upload_timed(const Image& im, std::span<const uint8_t> texels, std::string* error, UploadTiming* timing, bool fresh = false);
struct UploadStats { uint64_t images = 0, bytes = 0, sets = 0, waits = 0, wait_us = 0; };  // since the start; waits: for room, the GPU being behind
UploadStats upload_stats();
// (2026-12-27, speed) The texels of a new image, put into their staging memory by somebody else: the title's memory read, its elements put in order, averaged where the host keeps the texture smaller.
// Who replays needs the image only to name it; the texels are needed when the first work that may read it goes to the queue. Up to two helpers do it, below ordinary priority
// (GDK_TEXTURE_HELPERS=<0..2>, 2; 0: all at once, as before). What they have not begun by then the submitting thread does itself, what they are at is waited for (uploads_later.inl).
struct UploadWork {
  virtual ~UploadWork() = default;
  virtual void fill(uint8_t* to) = 0;  // runs once, on any thread; must take none of our locks. `to` is write-combined: to be written from front to back and never read
  std::atomic<uint32_t> state{0};      // 0: waits, 1: somebody is at it, 2: done
  std::atomic<uint32_t> by{0};         // which helper is, from 1
  uint8_t* staging = nullptr;          // `to`
};
bool uploads_later();  // whether there are helpers
bool upload_later(const Image& im, size_t bytes, std::shared_ptr<UploadWork> work, std::string* error);  // as upload() or upload_levels() of an image nothing names yet
void reach(UploadWork& work);  // afterwards it is done: by the caller, if nobody had begun
void reach_uploads();          // ... all that were given: before title memory goes away under them
void force_upload_helpers(int way);  // the self-tests: 0 none, 1 none but later all the same (the submitting thread does it), 2 and 3 one and two of them, -1 as the environment says
struct LaterStats { uint64_t given = 0, done = 0, taken = 0, waited = 0, busy_us = 0, taken_us = 0, wait_us = 0; };  // since the start; taken: done by a thread that needed them
LaterStats later_stats();
// The whole image from a caller-owned host-visible buffer holding im.bytes() packed texels (no
// staging allocation or copy); submits and waits, so the buffer may be refilled afterwards.
bool upload_from(const Image& im, const Buffer& staging, std::string* error);
bool download(const Image& im, std::span<uint8_t> texels, std::string* error);
// (2026-12-24, memory) An image's whole contents on the way to the host without waiting for them: of a depth image its depth (32-bit float), then its stencil.
class Readback {
 public:
  Readback() = default;
  Readback(const Readback&) = delete;
  Readback& operator=(const Readback&) = delete;
  ~Readback();
  bool start(const Image& im);
  bool done(bool wait);  // true also when it failed
  bool ok() const { return ok_; }
  std::span<uint8_t> bytes() { return {static_cast<uint8_t*>(staging_.map), size_}; }
 private:
  VkCommandPool pool_ = VK_NULL_HANDLE;
  VkFence fence_ = VK_NULL_HANDLE;
  Buffer staging_;
  size_t size_ = 0;
  bool pending_ = false, ok_ = false;
};
bool restore_texels(const Image& im, std::span<const uint8_t> bytes, std::string* error);  // what a Readback gave, into a new image of the same shape
bool download_depth(const Image& im, std::span<float> texels, std::string* error);  // the depth of a depth image
// (2026-12-24) GDK_GPU_PIXELS=1: the pixels of every draw are counted; =capture: those of the batches begun while this is on (the frame capture).
void count_draw_pixels(bool on);
// (2026-12-23) upload() into an image in use (GENERAL layout): only im's own level changes.
bool write_texels(const Image& im, std::span<const uint8_t> texels, std::string* error);

struct Sampler {
  VkSampler sampler = VK_NULL_HANDLE;
  Sampler() = default;
  Sampler(const Sampler&) = delete;
  Sampler& operator=(const Sampler&) = delete;
  Sampler(Sampler&& o) noexcept { std::swap(sampler, o.sampler); }
  Sampler& operator=(Sampler&& o) noexcept { std::swap(sampler, o.sampler); return *this; }
  ~Sampler();
};
Sampler make_sampler(const VkSamplerCreateInfo& info);

// (2026-12-22) `all` without the descriptor arrays that none of the SPIR-V `modules` uses (single buffers stay: callers pass them in
// order). A draw's set held ~2,000 descriptors, mostly for arrays its shaders never touch, and the driver's limit over all pools is
// about a million (exec226: "descriptor pool" once mesh draws doubled the sets). Array elements for a dropped binding are ignored.
std::vector<Binding> used_bindings(const std::vector<Binding>& all, std::initializer_list<std::span<const uint32_t>> modules);
// One element of an image or sampler array binding, for dispatch().
struct ArrayElement {
  uint32_t binding, index;
  VkImageView view = VK_NULL_HANDLE;  // storage / sampled images
  VkSampler sampler = VK_NULL_HANDLE; // samplers
  // (2026-12-14) buffer arrays (a storage / uniform binding with count > 1, e.g. the segment windows of
  // lifter Layout::segment_windows): such a binding is filled only through elements, never through `buffers`.
  const struct Buffer* buffer = nullptr;
};

// (2026-12-23) The samplers of an array binding that never change: every descriptor set (ComputeBatch::add, Batch::draw, pre_dispatch)
// whose layout has the array at this size gets them as one write, unless `elements` names that array itself. The 600-entry sampler palette
// was pushed and written element by element for every image dispatch and textured draw (exec272: 8-15% of the replay thread).
void set_fixed_samplers(uint32_t binding, std::span<const Sampler> samplers);

// M4: a graphics pipeline from a translated vertex and pixel program (both "main"), with the same
// descriptor layout as a compute pipeline (set 0 = `bindings`, visible to both stages): no vertex
// input (the vertex program fetches from memory), triangle lists, no culling, depth or blending,
// one colour attachment of `color` (dynamic rendering). Requires vkhost::info().graphics.
bool match_stage_inputs(std::span<const uint32_t> before, std::vector<uint32_t>& pixel);  // locations by name; true: something changed
std::unique_ptr<Pipeline> create_graphics(std::span<const uint32_t> vs, std::span<const uint32_t> ps, std::vector<Binding> bindings,
                                          VkFormat color, std::string* error, std::span<const uint32_t> gs = {},
                                          VkCullModeFlags cull = VK_CULL_MODE_NONE, VkFrontFace front = VK_FRONT_FACE_CLOCKWISE,
                                          const VkPipelineColorBlendAttachmentState* blend = nullptr,
                                          VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, bool primitive_restart = false,
                                          std::span<const VkFormat> extra_colors = {}, const DepthState* depth = nullptr, bool plain = false,
                                          std::span<const VkPipelineColorBlendAttachmentState> extra_blend = {});
// (2026-12-15) `extra_colors`: the formats of colour attachments 1..n (multiple render targets; VK_FORMAT_UNDEFINED = none
// there). (2026-12-23) `extra_blend`: their blend states; empty: written whole, without blending.
// A 2D colour target (kind 0 image usable as a colour attachment and a copy source; no storage).
Image make_color_target(VkFormat format, uint32_t width, uint32_t height, uint32_t texel_bytes, std::string* error, uint32_t levels = 1);
// An RGBA8 colour target that renders through an sRGB view (Image::srgb_view, render_srgb); pipelines
// drawing into it are created with VK_FORMAT_R8G8B8A8_SRGB.
// `render_srgb` false: the attachment is the UNORM view (values stored as written) while the sRGB
// view still serves sRGB sampling (an sRGB resource behind a UNORM render target view).
Image make_color_target_srgb(uint32_t width, uint32_t height, std::string* error, bool render_srgb = true, uint32_t levels = 1);
// One non-indexed draw of `vertices` (one instance, first vertex 0) into `target` over its whole
// extent; `clear` (four floats) clears it first, otherwise its contents are kept. Bindings as in
// dispatch(). Waits for completion; returns the GPU time in ms or a negative value.
double draw(const Pipeline& p, std::span<const Buffer* const> buffers, const Image& target, uint32_t vertices, const float* clear,
            std::string* error, std::span<const ArrayElement> elements = {});
// (2026-12-24, speed) `under` covers `target`, `over` is laid upon it (two full-target triangles; pipelines with one sampled image and one sampler). Sent off behind
// what the queue holds, not waited for: `target` and the views may be used by later work on the queue, and freed only once that is done (see finish_layers).
bool lay_over(const Pipeline& copy, const Pipeline& blend, const Image& target, VkImageView under, VkImageView over, VkSampler sampler, std::string* error);
void finish_layers();  // waits for every lay_over()
uint64_t count_chunks_made();  // (2026-12-27) how often a batch found no memory for its mesh counts and had some made, since the start (GDK_COUNT_CHUNKS)
// The same with 32-bit indices (one instance, no vertex offset: the vertex index is the index value).
double draw_indexed(const Pipeline& p, std::span<const Buffer* const> buffers, const Image& target, std::span<const uint32_t> indices,
                    const float* clear, std::string* error, std::span<const ArrayElement> elements = {});

struct DrawTicks { uint64_t taken = 0, written = 0; };  // (2026-12-26) processor time of a draw's descriptor sets, in time stamp ticks: to take one from its pool, to write it
DrawTicks& draw_ticks();
struct Direct {  // (2026-12-23) one descriptor of a kPlainSets pipeline
  uint32_t binding = 0;
  BindingType type = BindingType::storage_buffer;
  VkDescriptorBufferInfo buffer{};
  VkDescriptorImageInfo image{};
  uint32_t element = 0;  // of an array of images (Binding::count > 1, partially bound)
};

// M5 batching: graphics draws recorded into one command buffer, submitted and waited once
// (submit()). Consecutive draws into the same target share one dynamic-rendering pass (no load /
// store of the target between them; a clearing draw inside a pass clears with
// vkCmdClearAttachments). A change of target ends the pass and a global memory barrier orders its
// colour writes before later shader reads and attachment use. The batch owns each draw's buffers
// until submit(); pipelines and images must outlive it. Draws are not executed before submit().
class Batch {
 public:
  Batch();
  ~Batch();  // an unsubmitted batch is discarded
  Batch(const Batch&) = delete;
  Batch& operator=(const Batch&) = delete;
  // Bindings as in draw(): `buffers` in the order of the pipeline's buffer bindings. `indices`
  // empty: a non-indexed draw of `vertices`.
  // `scissor` (optional, 2026-12-09): the title's scissor rectangle in target pixels; null = the whole target.
  // (2026-12-15) `extra`: colour attachments 1..n (multiple render targets; a null image leaves that attachment out); an
  // extra target with `clear` set is cleared to zero when the pass opens.
  struct ExtraTarget {
    const Image* image = nullptr;
    bool clear = false;
  };
  bool draw(const Pipeline& p, std::vector<Buffer> buffers, const Image& target, uint32_t vertices, std::span<const uint32_t> indices,
            const float* clear, std::span<const ArrayElement> elements, std::string* error, const VkRect2D* scissor = nullptr,
            std::span<const ExtraTarget> extra = {}, const float* depth_range = nullptr,  // (2026-12-15) viewport min / max depth
            uint32_t instances = 1,  // (2026-12-16) instanced draws (the vertex program reads SV_InstanceID in v3)
            const Image* depth_target = nullptr, const float* depth_clear = nullptr,  // (2026-12-16) depth attachment; clear value when it opens
            uint32_t stencil_ref = 0, const uint32_t* stencil_clear = nullptr,  // (2026-12-16) stencil reference; stencil clear value
            const float* title_viewport = nullptr);  // (2026-12-22) x, y, width, height in the target's pixels (null: the whole target)
  // (2026-12-23) The descriptors of the next draw(), whose pipeline must be a `plain` one; draw() then only keeps `buffers` and ignores `elements`.
  uint64_t ended() const;  // (2026-12-26) the GPU's time stamp of its end, once it has been waited for (0: not known)
  void direct(std::span<const Direct> descriptors);
  void direct_take(std::vector<Direct>& descriptors);  // (2026-12-26, speed) the same without a copy: it takes the list and leaves another one, whose memory can be used again
  // (2026-12-24) The next draw() takes its indices from here instead of `indices` (left empty). What the buffer holds must stand until the batch is done.
  void index_buffer(VkBuffer buffer, VkDeviceSize at, VkIndexType type, uint32_t count);
  void name_draw(uint32_t pso);  // (2026-12-24) of the draws that follow, for GDK_GPU_TIMELINE
  // (2026-12-24) of the next draw(), instead of its pipeline's own. (2026-12-26) `bias` in the smallest steps of the depth buffer's format, as D3D12's DepthBias; `clamp` needs info().depth_bias_clamp
  void raster(VkCullModeFlags cull, VkFrontFace front, float slope_bias = 0.0f, float bias = 0.0f, float clamp = 0.0f);
  void count_samples(uint64_t query);  // (2026-12-26) the next draw() counts for this occlusion query of the title's (title_samples)
  void break_pass();  // (2026-12-22) ends the open rendering pass: the next draw may read what the pass wrote (its own depth attachment)
  // (2026-12-22) GPU time slices for draws: an instanced draw whose pixel program is heavy (kHeavyPsBytes of SPIR-V) is recorded as
  // instance ranges, each in its own command buffer and vkQueueSubmit. exec238 lost the GPU to one draw of up to 360 overlapping
  // quads with a 427 KB program (over the OS's ~2 s limit in one piece). Order and results are those of the whole draw.
  static void split_pre_dispatches(bool on);  // (2026-12-22) diagnosis: the mesh programs' dispatches are submitted and waited for on their own
  static constexpr uint32_t kHeavyPsBytes = 100u << 10, kSliceInstances = 16, kMaxDrawSlices = 64;
  // (2026-12-22) Such a draw over kTileMinPixels or more is also cut into tiles x tiles screen rectangles, however few its instances:
  // exec249 lost the GPU to 16 instances of a 1 MB program that covered most of 1280x672. Tiles are disjoint and each instance range
  // finishes all its tiles before the next one, so every pixel sees the instances in order. `tiles` follows the measured cost.
  static constexpr uint32_t kTileMinPixels = 1u << 16, kUnknownTiles = 4, kMaxTiles = 8;
  static constexpr uint32_t kMaxPieces = 256;  // submissions per draw: exec250 made 4,096 for one draw (slower, and the driver crashed soon after)
  static constexpr double kTileMs = 30.0;
  static uint32_t draw_tiles(double cost, uint32_t instances, uint64_t pixels, uint32_t ranges);
  static bool whole_draw(double cost, double longest, uint32_t instances, uint64_t pixels, double most) {  // (2026-12-27) no need for instance ranges: measured, and under `most` ms (GDK_WHOLE_DRAWS_MS, 15)
    return cost > 0 && longest > 0 && longest < most && cost * instances * (double(pixels) / 1e6) < most;
  }
  uint32_t draw_slices() const;  // extra submissions made for this batch's draws
  // (2026-12-22) A compute dispatch that runs before every draw of this batch (its own command buffer, submitted ahead of the draws'
  // in the same vkQueueSubmit, so render passes are not broken up): mesh programs run as compute. Bindings as in draw(); the batch
  // keeps `buffers`. The dispatches of a batch are not ordered among themselves; all their writes are visible to its draws.
  bool pre_dispatch(const Pipeline& p, std::vector<Buffer> buffers, uint32_t gx, std::span<const ArrayElement> elements, std::string* error, uint32_t tag = 0);
  // (2026-12-23) The same for a `plain` pipeline. What the descriptors name must outlive the batch.
  bool pre_dispatch(const Pipeline& p, std::span<const Direct> descriptors, std::span<const uint8_t> push, uint32_t gx, std::string* error, uint32_t tag = 0);
  // (2026-12-24, speed) A mesh call whose group count earlier GPU work writes (x, y, z at args + offset): read by one small dispatch ahead of all the
  // pre-dispatches, which puts out min(x * y * z, cap) groups for the program (times x_scale host groups) and `vertices` per group for the draw; `args`
  // must be readable for 256 bytes more. The number of the count, or ~0 (kMostCounts taken, or a failure). With cap 0 it is only looked at.
  static constexpr uint32_t kMostCounts = 4096;
  // (2026-12-26, speed) `first`: this is a later piece of the call, which begins with that group of it (at most 65535): x * y * z - first groups, at least none and at most cap.
  // counts_seen() has the whole call's x * y * z for each of its pieces.
  static constexpr uint32_t kMeshPiece = 512;
  // (2026-12-27, speed) `slot_bytes` (a multiple of 16, at most kMostSlot; with cap, x_scale 1 and first 0): the chip chooses the place for the groups' slots and lists of corners (mesh_list), one
  // behind the other in mesh_place()'s buffer, just as many as there are; an entry of the table behind that room, 16 bytes at the count's number, says {where the slots begin, where the list}. The
  // draw takes its corners from there with all of mesh_place()'s buffer as its slots. No room: nothing is drawn, and counts_seen() has bit 31.
  uint32_t mesh_count(VkBuffer args, VkDeviceSize offset, uint32_t x_scale, uint32_t cap, uint32_t vertices, std::string* error, uint32_t first = 0, uint32_t slot_bytes = 0);
  static constexpr uint32_t kMostSlot = 61440;
  struct MeshPlace { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceSize offset = 0; uint32_t from = 0, room = 0; };  // `room` bytes at `offset`, kMostCounts entries of the table behind them; free from `from` on
  void mesh_place(const MeshPlace& place);  // for all of the batch: the last one before it is sent stands
  uint32_t mesh_placed() const;             // once the batch is done: up to where its room was taken (0: it had none; beyond `room`: some found none)
  // (2026-12-24, speed) The same for a plain draw's arguments (D3D12_DRAW_ARGUMENTS, or _INDEXED_ with `most_indices` = what its index list holds): the draw after
  // use_count() takes them from there. Its first vertex / base vertex comes with them, the first instance is 0 as on the other path. counts_seen(): instances.
  uint32_t draw_count(VkBuffer args, VkDeviceSize offset, uint32_t most_indices, std::string* error);
  void use_count(uint32_t number);  // of the pre_dispatch and the draw that follow, instead of the numbers they are given; ~0: none
  // (2026-12-27, speed) The next draw, of what the mesh program given right before it puts out, takes its corners from the list that program leaves at `at` in `buffer`: 384 numbers a group
  // (mesh_lists.h). It says so with as many vertices as before, and is drawn without the list if it does not.
  void mesh_list(VkBuffer buffer, VkDeviceSize at, uint32_t groups);
  uint32_t counts() const;
  std::vector<uint32_t> counts_seen() const;  // once the batch is done: x * y * z of every count (0xFFFFFFFF: over the bounds)
  // Submits and waits. Returns the GPU time of the whole batch in ms (0 when empty), negative on failure.
  double submit(std::string* error);
  // Submits without waiting (a fence signals completion). The batch (its command buffer, buffers
  // and descriptor pools) must stay alive until wait() has returned. False on failure.
  bool submit_async(std::string* error);
  // After submit_async: the fence the GPU signals when the batch is done (VK_NULL_HANDLE otherwise). (2026-12-26) It may be asked and waited for only once the submission is on the queue:
  // recorder::reach(item()) first (recorder.h). over(): whether the batch is done, asked at any time.
  VkFence fence() const;
  uint64_t item() const;
  bool over() const;
  // After submit_async: waits for the fence and returns the GPU time like submit().
  double wait(std::string* error);
  // (2026-12-23) After a loss: how far the GPU came in this batch, by the timestamps it wrote (behind every draw, and with GDK_VK_FAULT_REPORT=1
  // behind the mesh stage and every piece; GDK_BATCH_TRAIL=2: behind every mesh dispatch). `names`: what draw k is called (a pso number).
  std::string progress(std::span<const uint32_t> names = {}) const;
  uint32_t draws() const;
  uint32_t passes() const;  // (2026-12-26; draw_slices() too) waits until all that was given is recorded
  // 2026-12-07: the whole of `im` from `staging` (im.bytes() tightly packed texels at staging.offset),
  // recorded at this point of the batch: everything recorded earlier (and, in queue submission
  // order, earlier batches) is done with the image first; later draws see the new texels. The batch
  // keeps `staging` until it is destroyed (an arena slice view stays owned by its arena). The image's
  // previous contents are discarded.
  bool copy_to_image(const Image& im, Buffer staging, std::string* error);
  uint32_t copies() const;  // clears included
  // (2026-12-23) The whole of a colour image to `color`, at this point of the batch (the title's ClearRenderTargetView). Integer images take
  // the values converted to integers.
  // (2026-12-23) Of an image with several levels only im's own is cleared; with `whole` all of them, whatever they held (a new image's first use).
  bool clear_image(const Image& im, const float color[4], std::string* error, bool whole = false);
  // (2026-12-26) The title's own copies into `dst` (its list slots 85 and 86), in the order of the draws: from another surface of the same size of texels, or from packed rows in `staging`
  // (`row` texels each, `rows` of them; the batch keeps the buffer). Levels, layers, places and sizes in texels; what is not named stays as it is. Surfaces, not their aliases.
  // `all`: the parts are all there is of `dst`, whatever it held (a new image has no layout until something defines it).
  struct CopyPart {
    uint32_t src_level = 0, src_layer = 0, dst_level = 0, dst_layer = 0, layers = 1;
    int32_t sx = 0, sy = 0, sz = 0, dx = 0, dy = 0, dz = 0;
    uint32_t w = 0, h = 0, d = 1;
  };
  bool copy_between(const Image& src, const Image& dst, std::span<const CopyPart> parts, bool all, std::string* error);
  bool copy_rows(Buffer staging, uint32_t row, uint32_t rows, const Image& dst, const CopyPart& part, std::string* error);
  // The depth of `src` (or its stencil) into a colour surface whose texels have as many bytes, bit for bit, by way of `way` (part.w x part.h texels; the batch keeps it).
  bool copy_depth(const Image& src, bool stencil, const Image& dst, const CopyPart& part, bool all, Buffer way, std::string* error);
  // Between two surfaces of one format, a part of the one scaled to a part of the other: left, top, right, bottom. Filtered where the format can be.
  struct ScaledPart {
    uint32_t src_level = 0, src_layer = 0, dst_level = 0, dst_layer = 0, layers = 1;
    std::array<int32_t, 4> from{}, to{};
  };
  bool scale_between(const Image& src, const Image& dst, std::span<const ScaledPart> parts, bool all, std::string* error);
  // (2026-12-26) One layer of a depth array the next draws read (ComputeBatch::add_depth_layer_copy, but in the order of the draws): what `slice` holds now, or, without one, `clear` all over.
  // `first_use`: nothing was put into the array yet.
  bool depth_layer(const Image* slice, const Image& array, uint32_t layer, bool first_use, float clear, std::string* error);
  // After submit(): the GPU time of each draw (ms), in recording order; (2026-12-26) -1: it had no stamps of its own. At most kTimedDraws of a batch have.
  // (2026-12-26, speed) The chip comes to a stop behind every stamp: of 96,998 pairs of draws in a timeline not one began before the one ahead had ended, and half of the draws took less than 7 us.
  // So only those have stamps whose time is wanted or which must run alone: programs that store (Pipeline::stores) or are heavy (kHeavyPsBytes: the cost steers the slices), more than kSliceInstances
  // instances, pipelines never measured, and all draws of every n-th batch for the sums in the log (GDK_DRAW_STAMPS, 16; 1: every batch, as before; 0: none).
  static void stamps(uint32_t every);  // in place of GDK_DRAW_STAMPS, for tests; ~0: that again
  // (2026-12-27, speed) Whether a draw gets stamps in a batch that has them only where needed. A stamp stops the chip: what is behind it begins when all ahead of it is over. For a small draw of
  // a large program that is the most part of its time: in the lab a draw of 4 pixels takes 17 to 35 us with a stop and 10 to 17 without, of 48 or 192 pixels 3 to 23 us less, from 1,200 on the same
  // (psos 58067, 57634, 57866: 4,400 instructions). The prison cell has 771 draws of such programs a picture, 4,515 in all (exec383), most of them small.
  // Now without: programs whose stores are only our own lists (Pipeline::notes_only), and large programs once measured, but for every kFreeDraws-th draw and as long as one of their draws of late took
  // kLongDrawMs or more (the cost steers the slices and tiles that keep a submission under the system's 2 s; a stop is little beside such a draw). As before: programs that store for the title, draws
  // of many instances, programs not measured yet. A batch that takes kDearBatchMs or more brings all stamps back for 10 s.
  // GDK_FREE_DRAWS=0: all as before.
  static bool stamp_wanted(const Pipeline& p, uint32_t instances);
  static void free_draws(int on);  // in place of GDK_FREE_DRAWS, for tests; -1: that again
  static constexpr uint32_t kFreeDraws = 64;
  static constexpr double kLongDrawMs = 3.0, kDearBatchMs = 60.0;
  static void dear_batch(double ms);  // a batch took so long: from kDearBatchMs on every large program has stamps for the next 10 s; below 0: that is over (tests)
  struct Stops { uint64_t alone = 0, beside = 0; };  // draws recorded with stamps around them and without, since the start
  static Stops stops();
  // (2026-12-26) A batch's pre-dispatches in the order of their pipelines (each where its first one stands) instead of the draws' (GDK_MESH_SORT=1); they are not ordered among themselves.
  static void sort_meshes(int on);  // in place of GDK_MESH_SORT, for tests; -1: that again
  static constexpr uint32_t kTimedDraws = 64;
  const std::vector<double>& draw_ms() const;
  // While pixels are counted (count_draw_pixels): fragment-shader invocations of each timed draw, and the samples that got past the depth and
  // stencil tests and the program's discards. Empty otherwise.
  const std::vector<uint64_t>& draw_px() const;
  const std::vector<uint64_t>& draw_passed() const;
  // (2026-12-27) What the draws of the batches that have stamps all through (one in 16: GDK_DRAW_STAMPS) are made of, as the chip counts it: runs of the vertex program, triangles before and
  // behind the clipping, runs of the pixel program. In recording order, `stamps`: which of draw_ms() have it. Empty for the other batches. GDK_DRAW_MAKE=0: never.
  struct Made { uint64_t vertices = 0, triangles = 0, left = 0, pixels = 0; };
  const std::vector<std::pair<uint32_t, Made>>& draw_made() const;
  // (2026-12-28, GDK_COUNT_SEEN) What every draw puts out, in the batches begun while it is asked for: 1 the samples that get past its depth and stencil tests and its program's discards; 2 the runs of
  // its vertex program and its triangles before and behind the clipping too (dearer: the chip comes to a stop for these numbers). 0: nothing is counted, as always without it. Nothing is drawn otherwise.
  static void count_seen(uint32_t how);
  // (2026-12-29, GDK_PLAY_SEE) 3: as 2, but no draw of such a batch has stamps for it, and the caller says for which draws the second kind is wanted.
  uint32_t see();  // the next draw() is counted: its number in draws_seen(), from 1 on; 0: this batch does not count
  // (2026-12-29) A draw whose pipeline has a rate (Pipeline::rated: skin, clothes and other large pixel programs in the play mode) gets 0 samples from the Iris Xe whatever it draws, at 1 x 1 pixels as well
  // (T/.txt). For such a one the runs of its pixel program are counted instead, times the pixels of a run. A program whose depth test comes behind it runs for hidden pixels, too: then it counts as
  // seen, which is the safe side. A chip that cannot tell the runs: no answer (Seen::counted false), and whoever asked draws it on.
  uint32_t see(bool why);  // why false: its samples only
  static bool asks_in_a_pass();  // the questions' places are emptied by the processor: a pass goes on
  struct Seen { uint64_t samples = 0, corners = 0, triangles = 0, left = 0; uint32_t draw = ~0u; bool counted = false, triangles_too = false, list = false, runs = false; };  // draw: which one of the batch it was (draw_ms()); list: mesh_list(); runs: `samples` are the runs of its pixel program (Pipeline::rated)
  const std::vector<Seen>& draws_seen() const;  // once the batch is done; number n at n - 1
  bool stamped() const;                         // once the batch is done: every draw of it has its time in draw_ms(), as far as they go (kTimedDraws), not only the dear ones
  // M31: a GPU timestamp for title memory, recorded at this point of the batch's command stream
  // (vkCmdWriteTimestamp, bottom of pipe: after all work recorded before it). Starts the batch if it
  // is empty (a batch with only title timestamps is still submitted). False when the batch's title
  // timestamp pool (kTitleTimestamps) is full or recording failed: nothing is recorded then.
  static constexpr uint32_t kTitleTimestamps = 256;
  bool write_title_timestamp(uint64_t address, std::string* error);
  uint32_t title_timestamps() const;
  // After the batch's fence has signalled: (address, ticks) of each title timestamp whose query
  // result is AVAILABLE (VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, never waits); `unavailable` counts
  // the others. Ticks are raw device timestamps (period info().timestamp_period_ns).
  std::vector<std::pair<uint64_t, uint64_t>> title_timestamp_results(uint32_t* unavailable) const;
  // (2026-12-26) The title's occlusion queries, handed out as the timestamps are: read once the batch is over, written before the signals (title_timestamps() counts them too,
  // so that a batch with nothing else goes out). `want_samples`: at this place the title asks for the counts of these queries, 8 bytes each from `address` on.
  static constexpr uint32_t kTitleQueries = 1024;
  struct TitleSamples {
    std::vector<std::pair<uint64_t, uint64_t>> counted;               // query, samples of one draw
    std::vector<std::pair<uint64_t, std::vector<uint64_t>>> wanted;   // address, queries (0: never begun)
  };
  bool want_samples(uint64_t address, std::vector<uint64_t> queries, std::string* error);
  TitleSamples title_samples() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// M33: a raw device timestamp (only the low `valid_bits` bits are meaningful; Vulkan
// timestampValidBits) extended to a monotonic 64-bit count. `state` holds the last extended value
// (start at 0). Results must be passed in GPU order (the replay publishes them batch by batch, in
// recording order). A raw value more than half the counter range below the previous one is a
// wrap: the count continues past it. valid_bits 64 (or more) passes values through; 0 returns 0.
uint64_t extend_timestamp(uint64_t raw, uint32_t valid_bits, uint64_t& state);

// Triangle strip -> triangle list, the replay's conversion (also used by the strip tests): triangle
// t of a strip is (t, t+1, t+2) when even and (t, t+2, t+1) when odd (the winding alternates and
// vertex t stays first: the provoking vertex in D3D and Vulkan); with `restart`, an index equal to
// `cut` ends the strip and starts a new one. `legacy_order` = the first version's odd order
// (t+1, t, t+2), kept only as the tests' negative control.
std::vector<uint32_t> strip_to_list(std::span<const uint32_t> strip, bool restart, uint32_t cut, bool legacy_order = false);

// (2026-12-15) Many dispatches in one command buffer, compute-to-compute barriers between them, one submit and one wait
// at flush(): the per-dispatch submit + vkQueueWaitIdle of dispatch() made ~1,500 title dispatches per frame cost
// seconds. Same binding rules as dispatch(). Buffers and pipelines passed to add() must stay alive until flush().
// (2026-12-22) Out-of-process driver compiles. Intel's driver compiler leaves hundreds of MB of private memory behind per large
// program (exec219's census: one compute pipeline +2,048 MB, three graphics pipelines +342 .. +717 MB; the story grew from 5.5 to
// 9.6 GB and then refused new pipelines). create() / create_graphics() first ask the pipeline cache; a large program it does not
// hold is compiled by a short-lived `gdkcompat vk-pipeline <request> <blob>` process, whose pipeline cache data comes back as a file.
// Any failure falls back to compiling here. GDK_PIPELINE_WORKER=0: off; GDK_PIPELINE_WORKER_KB: the least SPIR-V size (default 24).
// (2026-12-22) The pipeline store: one file of driver cache data per program, <hash of the creation request>.blob, next to the request
// itself (.req), in %LOCALAPPDATA%\\gdkcompat\\pipelines (GDK_PIPELINE_STORE=<dir> moves it, =0 turns it off). Every program that is
// asked for leaves its request there, so prebuild_main() can compile the missing ones between runs.
struct ProbeOnly {  // while alive, creations on this thread fail instead of compiling (probe_missed() then tells why)
  ProbeOnly();
  ~ProbeOnly();
};
struct StoreOnly {  // (2026-12-24, with ProbeOnly) ... and none is made at all: what the store has not got leaves its request there
  StoreOnly();
  ~StoreOnly();
};
std::filesystem::path pipeline_store_dir();  // empty: off
bool probe_missed();  // the last creation on this thread failed only because its program is not compiled yet
uint64_t room_in_job();  // (2026-12-27) bytes this process may still take before the memory limit of its job; ~0: none is set. What helpers of the same job hold is not counted
uint64_t take_helper_peak();  // (2026-12-27) the most memory a helper process of the driver took that this thread waited for since it last asked (bytes)
struct PeekOnly {  // (2026-12-26) while alive, creations on this thread make nothing and leave nothing behind: peeked() then says whether the store has that very program
  PeekOnly();
  ~PeekOnly();
};
bool peeked();
// `gdkcompat vk-prebuild [processes] [minutes]`: compiles the store's missing programs in helper processes, small ones first.
int prebuild_main(int processes, int minutes);
struct Prebuild {  // (2026-12-27) a request of the driver stage
  uintmax_t bytes = 0;
  std::filesystem::path file;
  bool current = false;  // this process's translation stage asked for it
};
// The order they are compiled in; stopgaps (requests without a width of programs the store has at one) are taken out, their number comes back. `first`: names, the dearest first.
size_t prebuild_order(std::vector<Prebuild>& todo, const std::vector<std::string>& first);
std::filesystem::path prebuild_test_request(const std::filesystem::path& dir, uint32_t width, uint32_t word);  // selftest-park
// Runs this executable once per argument string, `processes` at a time; done(index, exit code) under a lock.
int run_helpers(const std::vector<std::wstring>& args, int processes, int minutes, const std::function<void(size_t, uint32_t)>& done,
                int each_seconds = 900);
int pipeline_worker_main(const wchar_t* request, const wchar_t* blob);  // the helper process's body
// (2026-12-22) A graphics pipeline's request (<store>\<key>.req), read back.
struct GraphicsRequest {
  VkFormat color = VK_FORMAT_UNDEFINED;
  VkCullModeFlags cull = 0;
  VkFrontFace front = VK_FRONT_FACE_CLOCKWISE;
  VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  bool restart = false, has_blend = false, has_depth = false, plain = false;
  VkPipelineColorBlendAttachmentState blend{};
  DepthState depth{};
  std::vector<Binding> bindings;
  std::vector<VkFormat> extra;
  std::vector<VkPipelineColorBlendAttachmentState> extra_blend;
  std::vector<uint32_t> vs, ps, gs;
};
bool read_graphics_request(const std::filesystem::path& file, GraphicsRequest& out);
std::unique_ptr<Pipeline> create_graphics(const GraphicsRequest& q, std::string* error);
int draw_stress_main(const wchar_t* request, double seconds, uint32_t seed, int style);  // draw_stress.cpp
struct WorkerStats { uint64_t runs = 0, failures = 0, cache_misses = 0; };
WorkerStats pipeline_worker_stats();

// (2026-12-23) A submission of no work with a fence, signalled once everything submitted to the queue before it has finished (null: failed).
// The fence goes back with recycle_marker when it has been waited for. (2026-12-26) `item`: the submission's number, to be reached before the fence is (Batch::fence).
VkFence submit_marker(std::string* error = nullptr, uint64_t* item = nullptr);
void recycle_marker(VkFence f);
// (2026-12-29) The same without a submission: once `item` has been reached, *value is what the queue's timeline has to come to (fault::wait_progress). Null: there is no timeline, or no GDK_MARKER_VALUES=1; then the
// one with a fence. recycle_marker gives it back.
uint64_t* marker_by_value(uint64_t& item);
void recycle_marker(uint64_t* value);
void marker_values(int way);  // the self-test: 1 on, 0 off, -1 as the environment says
// (2026-12-23) Group counts the GPU reads when the dispatch runs (three dwords at args + offset, written by earlier work on the queue). A
// one-thread shader first copies them to `out` (64 bytes, mapped, GPU usage INDIRECT): x times x_scale, all zero when a count is over
// 65,535 or their product over `most` (an argument buffer a skipped program never filled must not start a dispatch without end).
struct IndirectGroups {
  VkBuffer args = VK_NULL_HANDLE;
  VkDeviceSize offset = 0;
  uint32_t x_scale = 1;
  const Buffer* out = nullptr;
  uint32_t most = 1u << 18;  // (2026-12-29) groups; fewer for a large program nobody has a time of (ComputeBatch::counts_for)
};
// (2026-12-26, speed) What a program's dispatches took lately, and what to expect of the next one whose groups only the GPU knows (ComputeBatch::indirect_ms). It was the longest reading, falling 5% with
// each further one. Now and then a reading is many times too long, because the GPU did something else meanwhile (709 ms once, of a program that takes 17 to 27), and for some thirty
// dispatches after it the processor waited for all the GPU had, to read their counts. Now it is the second longest of the last eight of about the same size. Only one over kAlarm counts by
// itself, as long as it is among them: the OS resets the GPU after 2 s in one piece, and exec326 lost it to a program that had read 998 and 742.
struct DispatchTimes {
  static constexpr double kAlarm = 600.0;  // ms
  struct One { float ms = 0; uint32_t groups = 0; };
  std::array<One, 8> last{};
  uint32_t n = 0;       // readings kept so far
  uint32_t recent = 0;  // the most groups lately, falling by an eighth with each reading
  One most;             // the most that steady() ever said, for the next run
  void add(double ms, uint32_t groups);
  uint32_t groups() const;    // the most among the last eight
  double steady() const;      // the second longest of those with at least half as many; the only one if there is one
  double expected() const;    // ms
  std::string text() const;
};
// (2026-12-27) Time stamp ticks the calling thread has waited for batches so far: whoever measures his own work takes them off.
uint64_t& waited_ticks();
// Pools of the sets whose arrays may change after they are bound that batches have now; the driver gives 1,048,576 such descriptors in all, 13,728 are in each.
uint32_t late_pools_out();
bool late_pools_short();     // so many that no queue may be longer than GDK_DEEP_BATCHES until some are back
uint32_t late_pools_most();  // ... at any time since it was asked last
// (2026-12-27, memory) How many descriptors of each kind a pool of plain sets has room for, a set: storage buffers, uniform buffers, sampled images, storage images, samplers. They were 10, 10, 32, 4 and 6
// for all, and a pool was full with its first kind: most programs have more buffers and fewer images. Now a quarter more than the sets seen have on average, looked at again and again. The same shape comes back
// unless one kind is short or a quarter of the whole can be saved. GDK_POOLS_FIT=0: as before.
using SetNeeds = std::array<uint32_t, 5>;
SetNeeds fitting_pool(const SetNeeds& now, const std::array<uint64_t, 5>& sums, uint64_t sets);
struct PoolsNow { uint32_t plain = 0, plain_out = 0, late = 0, late_out = 0; uint64_t descriptors = 0; SetNeeds a_set{}; };  // made and not destroyed; `late`: those for large arrays
PoolsNow pools_now();
class ComputeBatch {
 public:
  static constexpr uint32_t kRing = 256;          // slots at most (2026-12-27; 64 before)
  static uint32_t ring();                         // (2026-12-26) of this run: 10; 64 with GDK_DEEP_BATCHES over 16, all with the long queue. One less may be on their way while the next is recorded
  // (2026-12-27, speed) The long queue: so many batches of dispatches, and of draws, may be on their way at once. 32 of each are a fifth of a picture of the film: the replaying thread stood 45 to 79 ms
  // of each there (exec379), nearly always at the first dispatch behind a stretch of draws (pso 52523, eleven instructions, 4 ms a time), while the chip worked on the picture before; and later, when
  // the thread had its draws to prepare, the chip had nothing to do. More than GDK_DEEP_BATCHES only while there is room for them (deep()). GDK_LONG_QUEUE=<n>: 128 if not set; 0: as before.
  static uint32_t long_queue();
  static constexpr uint32_t kMostPending = 1000;  // dispatches one batch takes at most
  static uint32_t most_pending();                 // ... in this run (a long ring: 128, for each slot has pools of its own); submit before it is full
  static uint32_t deep();                         // (2026-12-26) for set_depth: the whole ring; of the long one as many slots as GDK_DEEP_BATCHES says, or long_queue() while there is memory for it
  static uint32_t deep_usual();                   // (2026-12-27) ... without the long queue
  uint32_t image_pools_made() const;              // (the self-test) pools of the old form's image sets
  ComputeBatch();
  ~ComputeBatch();
  bool add(const Pipeline& p, std::span<const Buffer* const> buffers, uint32_t gx, uint32_t gy, uint32_t gz,
           std::span<const ArrayElement> elements, std::string* error, uint32_t tag = 0, const IndirectGroups* indirect = nullptr);
  // (2026-12-23) A dispatch of a kPlainSets pipeline with its descriptors and push constants. direct_sets_left() == 0: submit first.
  bool add_direct(const Pipeline& p, std::span<const Direct> descriptors, std::span<const uint8_t> push, uint32_t gx, uint32_t gy, uint32_t gz,
                  std::string* error, uint32_t tag = 0, const IndirectGroups* indirect = nullptr);
  uint32_t direct_sets_left() const;
  // (2026-12-24, speed) Said right before add_direct for a dispatch of the title's; `ordered`: the title has a barrier between it and the dispatch before it. Where it
  // has none, small dispatches are kept back and recorded together, and the GPU runs them side by side. Without this call each one waits for the one before it.
  // (2026-12-27, speed) `touches`: all that dispatch may read and write (levels.h). Then a barrier of the title's keeps it only behind those it meets.
  void title_dispatch(bool ordered, const Touches* touches = nullptr);
  static constexpr uint32_t kSetTag = 4000000000u;  // the tag such a set is timed under (its groups: how many dispatches)
  // (2026-12-23) GPU ms to expect of an IndirectGroups dispatch of `tag`, by its last known size; negative: its counts have to be read by
  // the CPU (they passed the limit before).
  double indirect_ms(uint32_t tag, uint32_t cs_bytes) const;
  // (2026-12-29) Whether the chip may read the counts of `tag`'s next dispatch: it is expected to end within kCountsMs. A program that was never timed by itself, but whose groups
  // somebody has read, is judged by the set it ran in when it had some, or by the dearest program there is, twice (dearest()), and no longer by its size alone. groups_read: the processor read them after all, because this said no; so many groups they were.
  // GDK_COUNT_PRICES=0: the guess by the size, and what the processor reads leaves nothing behind.
  static constexpr double kCountsMs = 150.0;
  struct Counts { double ms = 0; bool chip = false; };
  Counts counts_for(uint32_t tag, uint32_t cs_bytes) const;
  void groups_read(uint32_t tag, uint64_t groups);
  void dearest(double each, uint32_t programs);  // ms a group of the dearest of so many programs that had 64 groups and more, in earlier runs
  struct PriceTally { uint64_t timed = 0, by_set = 0, by_dearest = 0, by_size = 0, refused = 0, read = 0, read_none = 0, careful = 0; };  // since it was asked last
  PriceTally take_prices();
  static void count_prices(int way);  // the self-test: 1 on, 0 off, -1 as the environment says
  // (2026-12-15) GDK_COMPUTE_TIMING=1: GPU time of every dispatch, summed per tag (add's `tag`) as batches complete;
  // drained by take_timings() as (tag, milliseconds, dispatches).
  struct Timing { uint32_t tag; double ms; uint64_t n; uint64_t groups = 0, unknown = 0; };  // (2026-12-26) groups: of all of them, counts the GPU read itself included; unknown: how many have a count nobody knows
  std::vector<Timing> take_timings();
  // (2026-12-26) What an earlier run saw of `tag`, as its first reading when it has none yet; and what this run saw of every tag with two and more (DispatchTimes::most). `readings`: for the log.
  void expect(uint32_t tag, double ms, uint32_t groups);
  std::vector<std::pair<uint32_t, DispatchTimes::One>> times_seen() const;
  std::string readings(uint32_t tag) const;
  double flush(std::string* error);  // submit and wait for everything; wall ms, or < 0 on failure; no-op when empty
  // (2026-12-15) A ring of 3 batches: submit() does not wait; the slot it leaves is waited for only when recording
  // comes back to it. Tickets number the submissions (last_ticket()); wait_ticket(t) waits for every submission <= t.
  bool submit(std::string* error);
  double wait(std::string* error);  // waits for every batch in flight; wall ms, < 0 on failure
  double wait_ticket(uint64_t ticket, std::string* error);
  bool in_flight() const;
  std::string progress() const;  // (2026-12-23) like Batch::progress, of the submitted batches: which timed dispatches ended

  uint64_t last_ticket() const;
  // Starts recording into the current slot (waiting for that slot's earlier submission) and returns false on
  // failure; slot() is its index (0..kRing - 1), for callers that keep per-slot memory.
  bool prepare(std::string* error);
  void set_depth(uint32_t slots);  // (2026-12-25) how many of the ring are used from the next prepare() on (2..kRing; 6 before)
  uint32_t slot() const;
  // (2026-12-27) How often prepare() waited for a batch because no more may be on their way, and for how many ms; since it was asked last.
  std::pair<uint32_t, double> take_place_waits();
  // (2026-12-15) A small buffer write (vkCmdUpdateBuffer, <= 64 KiB, 4-byte aligned) ordered after the dispatches before
  // it and before the ones after it.
  bool add_update(VkBuffer dst, VkDeviceSize offset, const void* data, uint32_t bytes, std::string* error);
  // (2026-12-22) has the submission with this ticket finished? Non-blocking (the GPU watchdog); caller serializes with the batch
  bool ticket_done(uint64_t ticket) const;
  // (2026-12-22) the depth aspect of `src` (a depth target, kept in GENERAL) into layer `layer` of `dst` (make_depth_array_image), in
  // batch order after everything submitted before; `first_use` moves `dst` from UNDEFINED to GENERAL first
  bool add_depth_clear(const Image& im, const float* depth, const uint32_t* stencil, std::string* error);  // see below
  bool add_depth_layer_copy(const Image& src, const Image& dst, uint32_t layer, bool first_use, std::string* error);
  // (2026-12-24) one aspect of the depth target `depth` to (`to_depth` false) or from its stand-in `color` (R32_SFLOAT for depth, R8_UINT for stencil,
  // the same size) through `buffer`: Vulkan has no storage view of a depth format, so a program that writes a depth buffer writes the stand-in.
  bool add_aspect_copy(const Image& depth, const Image& color, const Buffer& buffer, bool stencil, bool to_depth, bool first_use, std::string* error, uint32_t layer = 0);  // layer: of `color`
  // (2026-12-27, speed) The depth itself goes by a program (to the stand-in) and by a draw that writes depth (back): a copy by way of a buffer took 2.6 ms for 1920 x 1080 and 0.9 for 1280 x 720, a draw 1.2 and
  // 0.24, the program 0.9 and 0.18 where the buffer took 2.9 and 0.63 (T/agent52/prices.md), the same bits for every number from 0 to 1. GDK_DEPTH_WAY=0 or depth_ways(0): by the buffer, as stencils still do.
  static void depth_ways(int on);                          // the self-test; -1: as the environment says
  static std::array<uint64_t, 3> depth_ways_taken();       // by the buffer, by the program, by a draw
  static constexpr uint32_t kDepthWayTag = 4000000003u;    // stands where a pipeline's number does, for its times
  // add_depth_clear: the title's depth (and / or stencil) clear of a depth target, in batch order, for a surface that is read before the
  // next draw into it; both given: the image may be new (its old contents are dropped)
  // (2026-12-21) a buffer copy in batch order (title CopyBufferRegion / CopyMemoryToMemoryX after pending dispatches)
  bool add_copy(VkBuffer src, VkDeviceSize src_offset, VkBuffer dst, VkDeviceSize dst_offset, VkDeviceSize bytes, std::string* error);
  bool add_fill(VkBuffer dst, VkDeviceSize offset, VkDeviceSize bytes, uint32_t value, std::string* error);  // (2026-12-23) likewise
  // (2026-12-26) A box of one level and layer of an image (of a depth image its depth, or its stencil) into rows of a buffer, behind all that the queue got before, draws too: the title's readbacks.
  // `row`: texels from one row to the next, `rows`: rows from one slice to the next.
  struct ImageRows {
    uint32_t level = 0, layer = 0, x = 0, y = 0, z = 0, w = 0, h = 0, d = 1, row = 0, rows = 0;
    bool stencil = false;
  };
  bool add_image_rows(const Image& src, const ImageRows& part, VkBuffer dst, VkDeviceSize offset, std::string* error);
  // (2026-12-27) Many of them into one buffer, beside each other: one barrier ahead of all and one behind. Their places must not overlap. `there`: whether it will be (else `error` says why the last was not).
  struct RowsCopy {
    const Image* image = nullptr;
    ImageRows part;
    VkDeviceSize offset = 0;
    bool there = false;
  };
  bool add_images_rows(std::span<RowsCopy> copies, VkBuffer dst, std::string* error);  // false: none
  double recorded_ms() const;  // estimated GPU time of what is recorded and not submitted
  uint32_t pending() const;
  uint32_t last_cut() const;  // (2026-12-27) stretches::Cut of the dispatch given last
  uint64_t log_stretches();   // the stretches of the batch being recorded go into the file (stretches.h); the ticket it will have
  // (2026-12-16) image dispatches: descriptor sets with image / sampler arrays come from a smaller update-after-bind pool;
  // image_sets_left() says how many more fit in the current slot (0: submit first). add_image_dispatch_barrier() records a
  // full memory dependency on everything earlier on the queue (graphics passes included) and moves `undefined` images
  // (never used yet) to GENERAL, cleared to zero, ahead of the next add().
  uint32_t image_sets_left() const;
  bool add_image_dispatch_barrier(std::span<const VkImage> undefined, std::string* error);

 private:
  bool record(const Pipeline& p, VkDescriptorSet set, std::span<const Direct> descriptors, std::span<const uint8_t> push, uint32_t gx, uint32_t gy, uint32_t gz, std::string* error, uint32_t tag,
              const IndirectGroups* indirect);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// One dispatch of `p`: `buffers[i]` is bound at the i-th buffer binding of p.bindings, `elements`
// fill image / sampler array elements; waits for completion. Returns the GPU time in milliseconds
// (timestamps), or a negative value on failure (logged into *error).
double dispatch(const Pipeline& p, std::span<const Buffer* const> buffers, std::span<const uint8_t> push, uint32_t gx, uint32_t gy,
                uint32_t gz, std::string* error, std::span<const ArrayElement> elements = {});

}  // namespace gdk::hle::vkhost::compute
