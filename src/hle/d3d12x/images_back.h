#pragma once
// images_back.h (2026-12-27): what programs write into images goes back into the title's memory. On the console a texture is memory: a program's store lands there, and the title's processor may
// read it when the work is done. The title makes its sea that way (small programs write a new map of the waves in every picture) and floats its boats on the map it reads; here the stores went into an
// image of ours, and the memory behind it kept what it had. Shared by d3d12x.cpp (which images, images_back.inl) and replay.cpp (the way there, title_texels.inl).
// All of it on the thread that replays. GDK_IMAGES_BACK=0: as before.
#include <atomic>
#include <cstdint>
#include <string>

namespace gdk::hle::d3d12x {
inline std::atomic<uint32_t> g_images_waiting{0};  // how many images hold something that their memory has not
inline bool images_waiting() { return g_images_waiting.load(std::memory_order_relaxed) != 0; }
// Something that changes it is recorded: a dispatch that stores to it, or (`drawn`) a copy of the title's, which goes with the draws. The level in the key (level_of), or `whole`, any of them.
void image_written(uint64_t key, uint32_t pso, bool whole = false, bool drawn = false);
bool image_waits_in(uint64_t address, uint64_t bytes);              // one that waits lies in this memory: it goes there before anything else is written there
void images_back_now();                                             // all that wait, behind the dispatches recorded so far. Without g_compose_lock.
struct ImagesBack {
  bool on = true;
  bool own_only = true;                                     // GDK_IMAGES_BACK=2 (diagnosis): those in the title's mapped pages, too
  // (2026-12-27, exec play 13:53: the maps of the waves arrived in every picture and the boat sank all the same.) The sea's data for the processor come in rings of three: 128 x 128 of R16G16_UINT (pso 54367)
  // and three of 64 x 64 of four halves, all in rows (lay-out 0x100). The first stayed, being whole numbers, and was zeros for ever: a directory without entries.
  bool whole = true;                                        // those of whole numbers, too (GDK_IMAGES_BACK_WHOLE=0: they stay, as before)
  bool rows_first = true;                                   // what lies in rows is for the processor: it goes whatever the limit says (GDK_IMAGES_BACK_ROWS=0: as before)
  uint64_t in_rows = 0;                                     // bytes of those, since the last report
  // (2026-12-27, speed) What lies in rows is for the processor. The other lay-outs are the chip's: of the 370 to 383 images looked at in the film, the cafe, the cell (exec380) and at sea (exec381)
  // the processor touched only such as lie in rows, while some 45 others, 14 MiB of them, went back in every picture. So one that is not in rows stays here once `looks` rounds of `round` pictures have gone
  // by in which nobody read its memory: not the processor (its pages are taken out of the working set and looked at a round later), no program as a buffer. Whoever reads one later is seen in the same way:
  // from then on it goes back at every store, for good. What stayed until then is not put there afterwards: its memory may hold something newer. GDK_IMAGES_BACK_ROWS_ONLY=0: all go back, as before.
  bool rows_only = true;
  // (2026-12-29) Our own imports are no readers. When title memory is shown to the chip (gpuva.cpp) the driver brings in every page of the piece, up to 2 MiB with whatever lies in it, and a look at the working set takes that for the
  // processor's doing. In exec402 the pages of 22 images came back in one round at 00:43:42, 1.7 s behind a sweep, all pages of all of them, and later stretches that begin at a border of 256 KiB or 2 MiB; from then on they went back in
  // every picture for good. So a page that lies in a piece imported since the round began (or up to three pictures before: the driver may be late) says nothing: neither that somebody read it, nor that nobody did. Any other page that
  // came back is a read, a single one is enough, and from then on the image goes back for good, as before: 256 x 256 texels at 0x9fcec0000 have such a reader now and then, 8 pages, alone, in five plays. A read in the same round as an
  // import of the same piece is seen the next time. With GDK_PLAY_MODE=1, or GDK_IMAGES_BACK_IMPORTS=1; GDK_IMAGES_BACK_IMPORTS=0: whatever comes back is a read, as before.
  bool imports_apart = false;
  uint32_t round = 16, looks = 2;                           // GDK_IMAGES_BACK_LOOKS
  uint64_t stayed = 0, stayed_bytes = 0;                    // since the last report: images (each once a picture) and their levels
  uint64_t picture = ~0ull;                                 // (the self-test) instead of the picture shown last
  bool joined = true;                                       // the copies of a turn beside each other (GDK_IMAGES_BACK_JOINED=0: one after the other)
  bool each_time = false;                                   // (the self-test, which has no pictures) which resource lies there is looked up at every write, not once a picture
  uint32_t most_texels = 512;                               // a side: larger ones stay (GDK_IMAGES_BACK_SIZE)
  uint64_t most_bytes = 16ull << 20;                        // a picture (GDK_IMAGES_BACK_MB)
  uint64_t images = 0, parts = 0, bytes = 0, over = 0, failed = 0;  // since the last report
  std::string last;                                         // why the last one failed
};
ImagesBack& images_back();
// Who reads the memory of images that are not in rows (ImagesBack::rows_only).
inline std::atomic<bool> g_images_look{false};                                   // in two pictures of a round the buffers of all programs are compared with them
inline std::atomic<uint64_t> g_images_seen_lo{~0ull}, g_images_seen_hi{0};       // where they lie
void image_read_slow(uint64_t address, uint64_t bytes, uint32_t pso);
inline void image_read_in(uint64_t address, uint64_t bytes, uint32_t pso) {      // a program (0: a copy of the title's) reads this memory
  if (address < g_images_seen_hi.load(std::memory_order_relaxed) && address + bytes > g_images_seen_lo.load(std::memory_order_relaxed)) image_read_slow(address, bytes, pso);
}
struct ImageBackState { bool known = false, rows = false, read = false, stays = false; uint32_t quiet = 0, ours = 0; };
ImageBackState image_back_state(uint64_t surface);                               // (the self-test)
}  // namespace gdk::hle::d3d12x
