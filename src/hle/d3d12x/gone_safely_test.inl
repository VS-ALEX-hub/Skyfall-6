// gone_safely_test.inl (30 December 2026): depth_sizes_back.inl, gone_by_chip.inl and the names of fault.h (GDK_FAULT_NAMES). A part of selftest-park; GDK_TEST_ONLY=gone: this alone. g_compose_lock held.
void gone_safely_test(const std::function<void(bool, const std::string&)>& check) {
  namespace vc = vkhost::compute;
  namespace vf = vkhost::fault;
  const uint64_t at = 0x5C7000000000ull;
  std::string e;
  const auto is = [&](uint64_t a) -> DepthTarget* { const auto d = g_depth.find(a); return d == g_depth.end() ? nullptr : d->second.get(); };
  const auto let_go = [&](uint64_t a) {
    g_depth.erase(a), g_compose.erase(a | 1u), g_depth_meant.erase(a);
    for (auto s = g_depth_sizes.lower_bound({a, 0u, 0u}); s != g_depth_sizes.end() && std::get<0>(s->first) == a;) s = g_depth_sizes.erase(s);
  };
  const auto empties = [&](uint64_t a, uint32_t w, float v) {  // the title's ClearDepthStencilView at this size (slot 51)
    depth_sized_locked(a, w, w, true, true);
    auto& t = g_depth[a];
    if (!t) t = std::make_unique<DepthTarget>();
    t->clear_pending = true, t->clear_value = v, depth_written(*t);
  };
  uint32_t made = 0;
  const auto reads = [&](uint64_t a, uint32_t w) {  // a program that names it at this size (depth_target of bind_compute_images)
    depth_sized_locked(a, w, w, true, true);
    auto& t = g_depth[a];
    if (!t) t = std::make_unique<DepthTarget>();
    if (!t->image.image) t->image = vc::make_depth_image(w, w, &e, true), ++made;
    return t->image.image;
  };
  const uint64_t shadow = g_shadow_allowance_used;
  // The pool of 19:26:01, picture after picture: read at 768, emptied at 512. The old way first: it has to fail, or this test tells nothing.
  for (const int way : {0, 1}) {
    g_gone_safely_forced = way;
    const uint64_t a = at + (uint64_t(way) << 32);
    made = 0;
    VkImage first = reads(a, 768);
    const uint64_t place = vf::place_of(uint64_t(first));
    DepthTarget* const record = is(a);
    record->clear_pending = false, depth_written(*record);
    empties(a, 512, 0.5f);
    const VkImage second = reads(a, 768);
    const uint32_t made_again = made;
    empties(a, 512, 0.5f);
    const std::string there = place ? vf::describe(place + 0x1000) : std::string();  // (before the rounds below)
    if (!way) {
      std::set<std::pair<const void*, VkImage>> gone{{record, first}};
      uint32_t again = 0, rounds = 0;
      for (; rounds < 60; ++rounds) {  // record and handle of a map that is gone, met again in one that is new: a list kept from before would take it for the old one
        const VkImage now = reads(a, 768);
        again += rounds && gone.contains({is(a), now});
        gone.insert({is(a), now}), is(a)->clear_pending = false, empties(a, 512, 0.5f);
      }
      std::printf("selftest-park, gone: the old way: %u of %u new maps had the record and the handle of one that was gone\n", again, rounds);
      check(made_again == 2 && second != first, "the old way makes a second image of a size that is kept");
      check(!place || there.find("FREED") != there.npos, "the old way destroys the kept image at once: " + there.substr(0, 300));
      let_go(a);
      continue;
    }
    check(made_again == 1 && second == first, "the size that is kept comes back, though the address was only emptied at the other one");
    check(!place || there.find("768x768") != there.npos, "its image is named by its address: " + there.substr(0, 300));
    check(!place || there.find("live: ") != there.npos, "and stands on the chip: " + there.substr(0, 300));
    check(is(a) && !is(a)->image.image && is(a)->clear_pending && is(a)->clear_value == 0.5f, "the clear waits for the size it was meant for");
    check(reads(a, 768) == first && is(a) == record && !record->clear_pending, "the map comes back as it was, and nothing was emptied in it");
    for (int k = 0; k < 20; ++k) empties(a, 512, 0.25f), reads(a, 768);
    check(made == 1 && is(a) == record && g_depth_sizes.contains({a, 512u, 512u}), "twenty pictures: none is made anew");
    empties(a, 768, 0.75f);
    check(is(a) == record && record->clear_pending && record->clear_value == 0.75f, "emptied at its own size it is emptied");
    // Its image goes while a clear waits (another kind is wanted), after sizes have changed to and fro: that clear is of 768 still, not of the size asked for next
    const VkImage other = reads(a, 512);
    reads(a, 768);
    depth_kind_locked(*record, false, false);
    check(is(a) == record && !record->image.image && record->clear_pending, "a map of another kind is wanted: its image goes, its clear waits");
    check(reads(a, 512) == other && is(a)->clear_value == 0.25f, "a clear of one size does not empty the map of another");
    check(g_depth_sizes[{a, 768u, 768u}].depth.get() == record && record->clear_pending && record->clear_value == 0.75f, "it waits under its own size");
    reads(a, 768);
    // a second image of a kept size, however it came: it goes with the others, its record stays
    const size_t old = g_depth_old.size(), records = g_depth_records_gone.size();
    auto twin = std::make_unique<DepthTarget>();
    twin->image = vc::make_depth_image(768, 768, &e, true);
    DepthTarget* const twins = twin.get();
    g_depth_sizes[{a, 768u, 768u}].depth = std::move(twin);
    depth_sized_locked(a, 256, 256, true, true);
    check(g_depth_old.size() == old + 1 && g_depth_records_gone.size() == records + 1 && g_depth_records_gone.back().get() == twins && !twins->image.image, "a second one of a size is not destroyed at once, and its record stays");
    check((g_depth_sizes[{a, 768u, 768u}].depth.get()) == record, "the one that was in use is kept");
    let_go(a);
  }
  check(g_shadow_allowance_used == shadow, "the allowance for large maps is what it was");
  // A map that takes another kind has another count: the next image may get the handle of the last
  {
    DepthTarget d;
    d.image = vc::make_depth_image(64, 64, &e, false), d.clear_pending = true;
    const uint32_t parks = d.park.parks;
    depth_kind_locked(d, true, false);
    check(!d.image.image && d.park.parks != parks, "a list kept from before sees that the image went, whatever handle comes next");
  }
  // Out of use, but a batch may still name it
  if (g_inflights.empty()) {
    g_gone_by_chip.settle();
    const uint64_t all = g_gone_by_chip.waiting.size();
    g_gone_by_chip.add(vc::make_depth_image(64, 64, &e, true));
    check(g_gone_by_chip.waiting.size() == all, "nothing on its way: it goes at once");
    const auto behind = [&](uint64_t id) { auto i = std::make_unique<InflightBatch>(); i->causal_id = id; return i; };
    g_inflights.push_back(behind(g_causal_batch_id.load()));
    auto im = vc::make_depth_image(64, 64, &e, true);
    const uint64_t held = im.held;
    g_gone_by_chip.add(std::move(im));
    g_gone_by_chip.settle();
    check(g_gone_by_chip.waiting.size() == all + 1 && g_gone_by_chip.bytes >= held, "a batch of draws is on its way: it waits");
    g_inflights.clear(), g_inflights.push_back(behind(g_causal_batch_id.load() + 1));
    g_gone_by_chip.settle();
    check(g_gone_by_chip.waiting.size() == all, "only a later one is: it goes");
    g_inflights.clear();
    g_gone_safely_forced = 0;
    g_inflights.push_back(behind(g_causal_batch_id.load()));
    g_gone_by_chip.add(vc::make_depth_image(64, 64, &e, true));
    check(g_gone_by_chip.waiting.size() == all, "GDK_GONE_SAFELY=0: at once, as before");
    g_inflights.clear();
  }
  g_gone_safely_forced = -1;
  g_depth_old.clear();
  if (vf::names()) {
    auto im = vc::make_image(VK_FORMAT_R16G16B16A16_SFLOAT, 512, 300, 1, 0, 8, &e);
    const uint64_t place = vf::place_of(uint64_t(im.image));
    check(place != 0, "the driver says where an image lies");
    check(vf::describe(place).find("512x300") != std::string::npos, "and it is named: " + vf::describe(place).substr(0, 300));
    im = {};
    const std::string t = vf::describe(place);
    check(t.find("FREED") != t.npos && t.find("512x300") != t.npos, "also after it went: " + t.substr(0, 300));
    std::printf("selftest-park, gone: %s\n", vf::names_cost().c_str());
  }
}
