// What a host surface remembers for surface_park.inl. Included by d3d12x.cpp before the surfaces themselves.
struct Parked {
  uint64_t used = 0, tick = 0;  // the present and the time (ms) of the last lookup
  uint32_t parks = 0;           // how often the image went: rows that remember it compare this too (a new image may get the old one's handle)
  uint32_t patience = 1;        // more after each time it was wanted back soon
  bool away = false, zero = false, contents = false;  // contents: there is something to bring back
  uint64_t at = 0, bytes = 0, since = 0, failed_at = 0;
  uint32_t width = 0, height = 0, depth = 1, kind = 0, texel = 0;
  VkFormat format = VK_FORMAT_UNDEFINED;
  bool srgb = false, render_srgb = false;
  void now() { used = vkhost::present::presented(), tick = GetTickCount64(); }
};
