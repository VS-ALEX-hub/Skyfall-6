// (2026-12-23, speed) The descriptors a program's memory instructions use, as expressions of its user registers and of the memory these lead
// to: found once per program, evaluated on the CPU for every dispatch. An instruction whose descriptor registers hold one and the same
// expression on every path to it gets a real descriptor of its own on the host, bound before the dispatch; the program then neither loads
// the descriptor nor looks anything up by it. The others (an index that differs between threads, or that a loop computes) are not in
// `sites` and keep the tables. Assumption, as everywhere here: no dispatch changes the tables and constants its own descriptors come from.
struct Sem;
constexpr uint32_t kLeanCodeSegment = 254;  // address bits [47:32]; the draws' own words are at 255
struct DescriptorPlan {
  struct Node {
    enum Kind : uint8_t { user, constant, word, value, scc, any, wide_lo, wide_hi } kind = constant;
    uint32_t a = 0, b = 0;    // user: the register; constant: its value; word: the load and which of its dwords; wide: 0 lshl64, 1 lshr64, 2 ashr64, 3 bfm64
    const Sem* sem = nullptr;  // value / scc: the instruction's semantics
    std::array<int32_t, 5> x{-1, -1, -1, -1, -1};  // operands a, b, c, d and SCC in (-1: not read); any: is either non-zero
  };
  struct Load {
    int32_t lo = -1, hi = -1, soffset = -1, records = -1;  // records: a constant buffer load (NUM_RECORDS), whose hi also holds the stride
    uint32_t offset = 0, n = 0;
  };
  struct Image {
    std::array<int32_t, 8> words{};
    uint8_t dim = 1;  // MIMG DIM: 0 1D, 1 2D, 2 3D, 5 2D array
    uint8_t open = 0;  // the T# is only known at run time (no words): 1 for samples, 2 loads, 3 stores, 4 atomics; found through the open image table
    bool sampled = false, loaded = false, stored = false, atomic = false, compared = false;
    bool atomic64 = false;  // 64-bit maxima of a pixel at its own place (atomic64_check): done at the program's end, inside the host's interlock. Compute: in place, under a lock (pixel_locks)
  };
  struct Buffer {
    std::array<int32_t, 4> words{};  // pointer: (low, high, -1, -1)
    bool pointer = false, loaded = false, stored = false;
    bool formatted = false, selected = false, indexed = false;  // the accesses take the format, DST_SEL, the stride from the descriptor
    bool vector = false, scalar_open = false;  // read or written by vector instructions; by scalar loads at an offset that is not a constant
    bool open = false;     // read at an offset that is not a constant
    uint32_t reach = 0;    // bytes behind the base that its loads at constant offsets touch
    uint8_t found = 0;     // 1 the V#, 2 the address is only known at run time (no words): read through the memory windows (LeanBinding::open_memory)
    bool anywhere = false;  // LeanFacts::Buffer::rest is never 0: a descriptor table stands 16 or 32 bytes further in the next frame, and each place would be a
                            // variant of its own. Not the other buffers: what the driver does not know the place of it reads word by word, not in blocks (a
                            // layer of the upscaler with its weights 41 ms instead of 2.2).
  };
  struct Sampler {
    std::array<int32_t, 4> words{};
    bool open = false;  // the S# is only known at run time (no words): found through the open sampler table
  };
  struct Site {
    int32_t image = -1, sampler = -1, buffer = -1;
  };
  std::vector<Node> nodes;  // operands first
  std::vector<Load> loads;
  std::vector<Image> images;
  std::vector<Buffer> buffers;
  std::vector<Sampler> samplers;
  std::map<uint32_t, Site> sites;  // by the instruction's offset
  uint32_t open_images = 0, open_buffers = 0, open_samplers = 0;  // instructions whose descriptor is not one expression
  bool swaps = false;  // (2026-12-26) made with register swaps understood, because it had no fast form otherwise: a new text in any case, so it reads run-time memory by address
  int32_t layer_register = -1;  // (2026-12-24) the register with the group's number along Z, taken as a user register: such a program is sent layer by layer
  // Constants the program keeps behind its code and finds through s_getpc_b64: they lie at (kLeanCodeSegment << 32) + tail_at, which no title memory has.
  std::vector<uint32_t> tail;
  uint32_t tail_at = 0;
  mutable std::shared_ptr<void> host_tail;  // the host's copy (lean_bind.cpp)
};
// (2026-12-26) swaps: also where two registers change places by three XORs. By itself it is tried only when a store or an atomic goes to an image the plan cannot name (such a program has no
// fast form at all): a plan that names more descriptors lists them differently, and every request saved with the old list would be lost.
std::shared_ptr<const DescriptorPlan> descriptor_plan(const Program& p, uint32_t user_sgprs, bool wave64, int32_t layer_register = -1, bool swaps = false);  // (wave64: compares write a pair of registers)
// The memory instructions without a descriptor of their own, and why (surveys, tests).
void descriptor_open_sites(const Program& p, uint32_t user_sgprs, bool wave64, const std::function<void(uint32_t offset, const std::string& what, const std::string& why)>& f);
struct DescriptorValues {
  std::vector<std::array<uint32_t, 8>> images;
  std::vector<std::array<uint32_t, 4>> buffers, samplers;  // a pointer: (low, high, 0, 0)
  uint32_t unread = 0;  // descriptors that came from memory that could not be read (all zero)
};
// `user`: the registers from s0; `read(address, words, dwords)`: title memory, false when unreadable.
void evaluate_descriptors(const DescriptorPlan& plan, std::span<const uint32_t> user, const std::function<bool(uint64_t, uint32_t*, uint32_t)>& read,
                          DescriptorValues& out, uint64_t lowest = 0x10000);  // addresses below `lowest` are not read
// (2026-12-23, speed) Whether a compute program may run one thread per console wave: every host thread is a wave with a single active lane.
// The hardware launches such waves too (a group that is no multiple of the wave), so a program must give each thread its result in one:
// lane masks have one bit, no votes, no exchange. What remains are the instructions that really read another lane. Empty: it may;
// otherwise why not (`all`: every reason, for surveys).
extern bool lean_keep_descriptors;  // (survey) false: as before 2026-12-26, the words of a descriptor that only the program finds were left out unless something else read them
extern bool lean_waves_apart;    // (tests) emit_lean: each wave of a group a group of its own wherever that can be (LeanProgram::split)
std::string lean_ray_helpers(bool raw = false);  // (2026-12-24; tests) the shader functions of image_bvh_intersect_ray; they read through memory_at() and g_window[]
extern bool lean_waves_in_step;  // (tests) emit_lean: every group of several waves with its waves in step (LeanEmitter::W)
std::string one_lane_check(const Program& p, std::vector<std::string>* all = nullptr, const std::set<uint32_t>* done = nullptr, Stage stage = Stage::compute, bool mesh = false);  // done: offsets the emitter takes care of

// (2026-12-23, speed) The lean compute form (gfx10_lean.inl): one host thread per console lane, each a console wave of its own; registers as
// variables, real control flow, one binding per descriptor. For programs that pass one_lane_check and whose descriptors the plan all has.
// What it takes from the descriptors at translation time (the rest of a descriptor is the binding's range, view and sampler):
struct LeanFacts {
  struct Buffer {
    uint16_t stride = 0;    // if `indexed`
    uint16_t select = 0;    // DST_SEL, 12 bits, if `selected`
    uint8_t format = 0;     // if `formatted`
    uint8_t rest = 0;       // what is known of the base: 0 a multiple of 64 bytes; else bound from the multiple below it and the rest added by the program
                            // (LeanExtra::buffer_rest): 1 a multiple of 16, and the text says so (17 ms instead of 41), 2 nothing
    bool operator==(const Buffer&) const = default;
  };
  struct Image {
    uint16_t select = kLeanIdentity;  // what the host view leaves to the program of DST_SEL
    uint8_t type = 0;                 // of the view's texels: 0 float, 1 unsigned, 2 signed
    uint8_t load_class = 0;           // both read and written by the program: the storage view's format (Layout's typed-load classes), 0 none
    bool scaled = false;              // the host surface is smaller than the title's: texel coordinates are scaled (LeanExtra)
    bool compares = false;            // the host samples this format with a depth comparison
    bool operator==(const Image&) const = default;
  };
  struct Sampler {
    uint8_t compare = 0;   // DEPTH_COMPARE_FUNC, if its image has no `compares`
    bool linear = false;   // likewise: the magnification filter
    bool texels = false;   // FORCE_UNNORMALIZED: the coordinates count texels
    bool operator==(const Sampler&) const = default;
  };
  static constexpr uint16_t kLeanIdentity = 4 | 5 << 3 | 6 << 6 | 7 << 9;
  std::vector<Buffer> buffers;
  std::vector<Image> images;
  std::vector<Sampler> samplers;
  bool counted = false;  // (2026-12-25) the dispatch says how many threads there are, not groups (DispatchX): the ones past them start switched off (LeanExtra::thread_count)
  bool many = false;     // (2026-12-26) it asks for more images at run time than the arrays hold: the form with the larger ones (kLeanMany)
  bool operator==(const LeanFacts&) const = default;
};
inline constexpr uint32_t kLeanLocks = 4096;           // (2026-12-24) one for each texel of a 64 x 64 square, repeated over the image
inline constexpr uint32_t kLeanUniformBytes = 65536;  // scalar loads at constant offsets below this read a uniform buffer
struct LeanBinding {
  enum Kind : uint32_t {
    uniform_buffer, storage_buffer, sampled_image, storage_image, sampler, compare_sampler,
    open_table, open_want,     // the open image table (a uniform buffer) and the T#s it lacks (a storage buffer)
    open_floats, open_uints,   // arrays of images to read, `index` = their DIM; lean_open_count() elements
    open_memory, open_memory_table, open_memory_want,  // the memory windows (kLeanWindows storage buffers), which there are (a uniform buffer), what they lack
    open_samplers, sampler_table, sampler_want,        // kLeanOpenSamplers samplers, where each stands (a uniform buffer), the S#s it lacks (a storage buffer)
    mesh_output,                                       // a mesh program's slots (mesh_slot_bytes), a storage buffer
    pixel_locks                                        // kLeanLocks words, zero when free: the texels a compute program takes 64-bit maxima of
  } kind = uniform_buffer;
  uint32_t binding = 0, index = 0;  // index: into the plan's buffers, images or samplers
};
// (2026-12-23, speed) Images whose T# a program only finds at run time (the shadow map of the light a loop is at, out of the bindless heap):
// the shader looks the T# up in a table the host fills for each dispatch and indexes an array of images; a T# that is not in it goes into
// the program's list of wanted ones and reads as zeros this once.
// Table: uint4[1 + kLeanOpenRows]; [0].x a multiplier; the row of a T# with key k stands at (k * [0].x) >> 25 or one of the kLeanOpenProbes - 1
// places behind it: {k, flags, host size / title size in 1 / 256 as x | y << 16, title width - 1 | (height - 1) << 16}. Flags: bits 0-7 the index in the array,
// 8 integer, 9 DST_SEL (bits 16-27) not in the view, 10 a depth format (compare samplers), 12-14 the DIM of the array it stands in; ~0: known, nothing to bind.
// Wanted: uint[4 + 8 * kLeanWanted]; [0] != 0: something is there; then T#s, all zeros where free.
inline constexpr uint32_t kLeanOpenRows = 128, kLeanOpenProbes = 3, kLeanWanted = 32;
// (2026-12-26) LeanFacts::many. One program draws all the distant trees of the city, three textures a kind of tree: exec347 asked for 336 different ones in ten seconds, 64 had a place, the
// others read as nothing. Where that was a tree's colour differences its red and blue fell to 0: neon green. The programs that shade what the rays hit asked for up to 283.
// This form's arrays are larger, and so is its table: uint4[1 + kLeanManyBuckets + kLeanManyRows]; [0].x a multiplier; the four keys of bucket b at [1 + b]; the row of its key j,
// {flags, scale, size, 0} as above, at [1 + kLeanManyBuckets + 4 * b + j]. With p = k * [0].x a key stands in bucket p >> 24 or in bucket (p >> 16) & 255. Bits 28-31 of the flags are
// bits 8-11 of the index. Its list of wanted ones has kLeanManyWanted places.
inline constexpr uint32_t kLeanManyBuckets = 256, kLeanManyRows = 4 * kLeanManyBuckets, kLeanManyWanted = 256;
inline constexpr uint32_t kLeanMany = 8;  // in LeanBinding::index of open_table, open_floats and open_uints: they are this form's
constexpr uint32_t lean_open_count(uint32_t index, bool integers) {  // `index`: LeanBinding::index, the DIM
  const uint32_t dim = index & 7;
  if (index & kLeanMany) return integers ? (dim == 1 ? 32 : 8) : dim == 1 ? 512 : dim == 5 ? 64 : 16;
  return integers ? (dim == 1 ? 16 : 8) : dim == 1 ? 64 : dim == 5 ? 24 : 12;
}
constexpr uint32_t lean_open_key(const uint32_t* t) {  // open_image() in the shader
  const auto r = [](uint32_t x, uint32_t n) { return x << n | x >> (32 - n); };
  return t[0] ^ r(t[1], 7) ^ r(t[2], 13) ^ r(t[3], 19) ^ r(t[4], 25);
}
// (2026-12-23, speed) Buffers whose V# or address a program only finds at run time (the constants of the light a loop is at): read through windows of
// up to 1 GiB onto the title's memory, one for each 512 MiB of addresses that is in use. Table: uint4[kLeanMemoryTable]; its first 2,048 bytes give for each
// 512 MiB the window's number + 1 (0: none); then 256 bits per window, one for each 2 MiB that is imported. What is not goes into the wanted list, uint[4 +
// kLeanMemoryWanted] ([0] != 0: something is there; then numbers of 2 MiB pieces + 1, 0 where free). Without a window: the last element, zeros.
// (2026-12-24) Programs that store there have the table with 256 more bits per window: the pieces the host knows they store to (it orders their readers behind
// them). Others are asked for with bit 19 set in their number.
inline constexpr uint32_t kLeanWindows = 32, kLeanMemoryTable = 128 + 2 * kLeanWindows, kLeanMemoryPutTable = kLeanMemoryTable + 2 * kLeanWindows, kLeanMemoryWanted = 64;
// (2026-12-26, speed) Behind that, for programs that read without the windows (LeanEmitter::raw_reads): the address on the GPU of each 4 GiB of title addresses, a uint2 each, 0: none.
inline constexpr uint32_t kLeanMemorySegments = kLeanMemoryPutTable, kLeanMemoryAll = kLeanMemorySegments + 128;
extern uint32_t lean_narrow_stores;  // (2026-12-26, speed) the stores narrower than a word the device has: 8 | 16 bits (LeanEmitter::narrow_width)
extern bool lean_raw_memory;  // every program that only reads there, not just those that trace rays (their texts all change: hours of compiling)
extern bool lean_byte_dots;   // (2026-12-26, speed) the device has a dot product of four signed bytes of its own (LeanEmitter::chip_dot)
extern bool lean_half_floats; // (2026-12-27, speed) the device computes with 16-bit floats and keeps their denormals (LeanEmitter::chip_halves)
// (2026-12-23) Samplers whose S# a program only finds at run time. Table: uint4[1 + kLeanSamplerRows / 4]; [0].x a multiplier; the row of an S# with key k is
// (k * [0].x) >> 25: the sampler's number + 1 | the key's low 24 bits << 8, 0 where there is none. An S# without a row takes element 0 this once and goes
// into the wanted list, uint[4 + 4 * kLeanSamplersWanted] ([0] != 0: something is there; then S#s with lean_sampler_mask, all zeros where free).
inline constexpr uint32_t kLeanOpenSamplers = 32, kLeanSamplerRows = 128, kLeanSamplersWanted = 16;
inline constexpr uint32_t kLeanSamplerMask[4] = {0x71FFu, 0xFFFFFFu, 0x0CF00000u, 0xC0000000u};
constexpr uint32_t lean_sampler_key(const uint32_t* w) {  // open_sampler() in the shader
  const uint32_t a = w[0] & kLeanSamplerMask[0], b = w[1] & kLeanSamplerMask[1], c = w[2] & kLeanSamplerMask[2], d = w[3] & kLeanSamplerMask[3];
  uint32_t k = (a * 0x9E3779B1u) ^ (b * 0x85EBCA77u) ^ ((c >> 20 | d >> 18) * 0xC2B2AE3Du);
  return k ^ (k >> 15);
}
struct LeanExtra {  // a dword the host computes per dispatch, behind the user registers in the push constants
  enum Kind : uint32_t {
    buffer_rest,  // base & 63
    image_scale,  // host size / title size in 1 / 256, x | y << 16
    image_step,   // 1 / the title's width, height, depth as floats (`part` 0..2)
    image_size,   // the host surface's width, height as floats (`part` 0..1)
    thread_count  // the dispatch's threads along X, Y, Z (`part` 0..2), with LeanFacts::counted
  } kind = buffer_rest;
  uint32_t index = 0, part = 0;
  bool operator==(const LeanExtra&) const = default;
};
// (2026-12-24, diagnosis) GDK_PIXEL_TRACE=<instructions>[,<instructions>...]: pixel and compute programs of that many instructions keep what each of them puts into a
// register, for one pixel out of kLeanTraceGrid x kLeanTraceGrid (compute: one thread of every 23rd group; group x, y, thread), behind the list of wanted memory (open_memory_want): [2] counts the pixels; the slot of pixel
// n is at kLeanTraceAt + n * kLeanTraceSlot: x, y, depth, 0x600DF00D once it is through, 4 zeros, then the values. LeanProgram::trace says which is which.
bool lean_traced(const Program& p, const Layout& l);
inline constexpr uint32_t kLeanTraceAt = 1024, kLeanTraceSlot = 49152, kLeanTraceSlots = 160, kLeanTraceGrid = 80, kLeanTraceDone = 0x600DF00D;
struct LeanProgram {
  std::string hlsl, error;  // error: why there is no lean form (hlsl empty)
  std::string trace;        // (lean_traced) a line for each kept value: its number, the instruction's offset, the register
  std::string notes;        // branches by lane, votes, barriers
  std::string unkept;       // (2026-12-26) registers the text reads though nothing kept their values: must be empty
  std::vector<LeanBinding> bindings;
  std::vector<LeanExtra> extras;  // from byte 16 * push_user of the push constants
  uint32_t push_user = 0;         // uint4s of user registers in front
  uint32_t push_bytes = 0;
  bool derivatives = false;       // uses the host's compute derivatives (VK_KHR_compute_shader_derivatives, linear groups)
  bool quads = false;             // uses quad operations of the subgroup
  // (2026-12-24) Host groups per console group, side by side along X: a group whose waves share nothing (no LDS, no barrier) has each of them as a group of
  // its own. Then a wave may go its own way with exchanges on it: they are barriers among all threads of the host's group.
  uint32_t split = 1;
  // (2026-12-23) vertex and pixel programs (Layout::stage): one host invocation per console lane, the interface of the old form's stages (either
  // form of the other stage fits). The user registers and extras come in a uniform buffer: push constants are too few for two stages.
  uint32_t push_binding = ~0u;    // its binding; compute: ~0, push constants
  uint32_t attributes = 0, flat_copies = 0, half_copies = 0;  // as EmitResult's
  bool discards = false;          // pixel: may discard
  // (2026-12-23) mesh programs (Layout::mesh, stage compute, wave64, threads 128, user_sgprs 32: s16.. are the title's, s0..s15 zeros for descriptor_plan):
  // one host group of 128 threads per console group, the slots and push words 0..19 as the old form's (g_user). Every program begins with
  // wave 0 passing the group's number to wave 1 and ends with wave 0 passing it the vertex and primitive counts, both through shared memory. Here each
  // thread computes these by itself and goes wave 0's way; its number in the group is the lane's. No barrier, unless the program shares more.
  uint32_t mesh_clips = 0;        // clip-distance float4s of a vertex; `attributes` as above
};
// `first_binding`: the bindings count from it (the two stages of a draw share one descriptor set).
bool lean_renewed(uint64_t program, size_t instructions);  // (2026-12-26) for Layout::renewed: lean_renewed.inl. `program`: the first 16 digits of lean_code_key
LeanProgram emit_lean(const Program& p, const Layout& layout, const DescriptorPlan& plan, const LeanFacts& facts, uint32_t first_binding = 0);
// (2026-12-23) Whether the lane masks of a vertex or pixel program take a pair of registers (its wave size is in state that is not decoded): 64-bit
// instructions on EXEC only come in such programs. Without any instruction that tells, the answer does not matter.
bool wide_masks(const Program& p);
uint32_t program_attributes(const Program& p);  // the parameters a vertex program exports, the attributes a pixel program reads: 0..max (EmitResult::attributes)

