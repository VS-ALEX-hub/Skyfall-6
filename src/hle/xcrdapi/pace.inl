// pace.inl: part of xcrdapi.cpp (2026-12-26, exec349).
// What a request has filled, for a crash report (hle/diag_loads.h).
void note_load(const Request& r) {
  const bool paged = r.options & kPageDestination, whole = paged || (r.options & (kZlib | kBcpackMask));
  if (paged) loads::note_pages(static_cast<const uint64_t*>(r.destination), r.page_offset & 0xFFFF, r.destination_size, r.offset);
  else loads::note_address(uint64_t(reinterpret_cast<uintptr_t>(r.destination)), whole ? r.destination_size : r.source_size, r.offset);
}
// GDK_DSTORAGE_PACE=<MiB a picture>: the title hears of its batches no earlier than from a device that loads so much in the time one of its pictures takes, one batch after the other. The console's loads
// 4.8 GB/s, that is 150 MiB in a thirtieth of a second. A picture takes 300 to 500 ms here, and in it the reader can answer three times that: more than the title ever sees between two of its pictures.
// Only the answer waits, the bytes are there. The time runs on without presents, so a title that waits for a load inside of a picture gets it.
void pace(const std::vector<Command>& work, int64_t now) {
  if (!pace_mib()) return;
  static std::mutex m;
  static double busy = 0;  // until when that device has work
  std::lock_guard g(m);
  busy = std::max(busy, double(now));
  for (const Command& c : work) {
    if (!c.is_status) busy += double(c.request.destination_size) / double(pace_mib() << 20) * double(pictures::usual_us());
    else if (c.index < c.array->ready.size()) c.array->ready[c.index].store(int64_t(busy), std::memory_order_relaxed);
  }
}
