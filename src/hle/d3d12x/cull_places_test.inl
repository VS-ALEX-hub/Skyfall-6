  // cull_places_test.inl (2026-12-26), a part of selftest_park: where the culling of instances stores (cull_places.h), and who waits for it (cull_check.inl).
  {
    constexpr uint64_t kAt = 0x18F00000, kBytes = 0xAE00000;
    std::map<uint64_t, uint32_t> memory;  // words of the title's; what is not there cannot be read
    const auto put = [&](uint64_t at, std::initializer_list<uint32_t> w) { for (const uint32_t v : w) memory[at] = v, at += 4; };
    const auto read = [&](uint64_t at, void* to, size_t bytes) {
      for (size_t k = 0; k < bytes; k += 4) {
        const auto w = memory.find(at + k);
        if (w == memory.end()) return false;
        std::memcpy(static_cast<uint8_t*>(to) + k, &w->second, 4);
      }
      return true;
    };
    const uint32_t globals = 0x18E00000, tables = 0x1A59FEE0, none = ~0u, list = uint32_t(kAt) + 0x5F200;
    const auto scene = [&] {  // two models as exec346 recorded them, the second with two draws and two levels
      memory.clear();
      put(globals + 0xAC0, {uint32_t(kAt), 0, uint32_t(kBytes), 0x31014FAC});
      put(tables, {list, 4u << 16, 6, 0x1014FAC});
      put(list, {0x9164, 0x98F1, 0x98F0, 0, 0, 0});  // (the low bits do not count)
      put(kAt + 0x98F0, {0x6DFFC00, 0x6DFFC00, 0x9844, 0x2B500, none, none, none, none, 0, 0x9800, 0x1501B, none, none, 0x5DAA9C0, 0, 0, 4, 0x8001501B, 0, 0x9780, 1, none, 0x63880});
      put(kAt + 0x9844 + 0x68, {0, 1, 1, 1, 1, 0, 1});
      put(kAt + 0x9164, {0x6DFFC00, 0x6DFFC00, 0x909C, 0x2AC00, 0x2A000, none, none, none, 0, 0x9000, 0x1AB37, none, none, 0x5DAAA70, 0, 64, 5, 0x8001AB37, 0, 0x8F80, 1, none, 0x638A0});
      put(kAt + 0x909C + 0x68, {0, 1, 2, 2, 2, 0, 2});
    };
    using Places = std::vector<std::pair<uint64_t, uint64_t>>;
    const auto places = [&](uint32_t groups, Places& p, Culls kind = Culls::instances) { return cull_places({globals, tables, groups, kAt, kBytes, kind}, read, p); };
    const Places want = {{kAt + 0x9000, 0x800 + 20 * 4}, {kAt + 0x63880, 0x20 + 16 * 8}, {kAt + 0x2A000, 0x1500 + 16 * 4}};
    scene();
    Places p, q;
    check(places(3, p) && p == want, std::format("culling: the arguments of its draws, those of its mesh calls and its lists, {} places", p.size()));
    check(places(0, q) && q == want, "culling: the same when the GPU counts the groups, by the entries of the list");
    const auto kind = [](std::string_view key, bool more) { return culls_instances(key, more); };
    check(kind("9fe4cbd12ae204470000", false) == Culls::instances && kind("83bdef01e4b04881", false) == Culls::instances && kind("0dea472d15061123", false) == Culls::no && kind("ea4c0653e9ddffc4", false) == Culls::no,
          "culling: the two programs, no other (GDK_CULL_MORE=0)");
    check(kind("9fe4cbd12ae20447", true) == Culls::instances && kind("0dea472d15061123", true) == Culls::instances && kind("c944a2a4d191be75", true) == Culls::instances &&
              kind("1e849901b9b5941a", true) == Culls::instances && kind("916fee86e0585e90", true) == Culls::instances && kind("ea4c0653e9ddffc4", true) == Culls::closes && kind("cdbdcdda18af68b2", true) == Culls::no,
          "culling: the seven programs, no other");
    {  // the one that goes over the arguments of all draws, +0x84 of the model of them, and one behind
      Places r;
      check(!places(3, r, Culls::closes) && r.empty(), "culling: a model whose number of draws cannot be read counts as all of the memory");
      put(kAt + 0x9844 + 0x84, {1}), put(kAt + 0x909C + 0x84, {2});
      check(places(3, r, Culls::closes) && r == want, "culling: few draws, all within the room of the four views");
      r.clear(), put(kAt + 0x9844 + 0x84, {30}), put(kAt + 0x909C + 0x84, {2});
      check(places(3, r, Culls::closes) && r == Places{{kAt + 0x9000, 0x800 + 20 * 31}, {kAt + 0x63880, 16 * 31}, {kAt + 0x2A000, 0x1500 + 16 * 4}}, "culling: the arguments of all draws of a model and the one behind them");
      r.clear();
      check(places(3, r) && r == want, "culling: the other programs do not ask for that number");
      scene();
    }
    const auto refused = [&](const char* what, uint32_t groups, auto&& change) {
      scene(), change();
      Places r;
      check(!places(groups, r) && r.empty(), std::string("culling: all of the memory counts when ") + what);
    };
    refused("the list is shorter than the call", 7, [] {});
    refused("a record cannot be read", 3, [&] { memory.erase(kAt + 0x9164 + 36); });
    refused("the list lies elsewhere", 3, [&] { put(tables, {0x12340000}), put(0x12340000, {0x9164, 0x98F0, 0x98F0}); });
    refused("the records are read through another buffer", 3, [&] { put(globals + 0xAC0, {uint32_t(kAt) + 16}); });
    refused("a model has more draws than one can have", 3, [&] { put(kAt + 0x909C + 0x70, {100000}); });
    refused("no entry of the list is taken", 0, [&] { put(list, {0, 0, 0}); });
    const bool was_lazy = vkhost::gpuva::lazy();
    vkhost::gpuva::set_lazy(true);
    if (auto* const title = static_cast<uint8_t*>(xmem::gpu_alloc(1 << 20, false))) {
      g.unlock();
      const replay::CullCheck c = replay::cull_check(title);
      g.lock();
      check(c.ran, "culling: the test with the chip runs: " + c.why);
      check(!c.ran || c.whole_waits, "culling: with the whole buffer the read of a table waits, as it did");
      check(!c.ran || (c.table_free && c.beside_free), "culling: with the places known it does not, in the same 64 KiB either");
      check(!c.ran || (c.args_wait && c.over), "culling: a read of the place itself waits, and only until the batch is over");
      check(!c.ran || c.chip_ordered, "culling: what the chip reads anywhere in the buffer comes behind the batch");
      xmem::gpu_free(title);
    } else {
      check(false, "culling: memory for the test");
    }
    vkhost::gpuva::set_lazy(was_lazy);
  }
