  // dispatch_cost_test.inl (2026-12-27), a part of selftest_park: the queue of dispatch batches and what is outstanding in it (queue_check.inl).
  if (vkhost::backend() == vkhost::Backend::vulkan) {
    g.unlock();
    const replay::QueueCheck c = replay::queue_check(1200);
    g.lock();
    check(c.ran && !c.wrong, std::format("queue: 1,200 batches behind a busy chip, up to {} of them on their way: each reads its own words ({} do not) {}", c.most, c.wrong, c.why));
    check(!c.may || c.most > 40, std::format("queue: the long one takes more than 40 at once ({} may, {} were)", c.may, c.most));
    check(!c.may || c.rounds, std::format("queue: where the arena comes round to a batch on its way, that is waited for ({} times)", c.rounds));
    check(!c.pages, std::format("queue: the pages of every batch are marked until it is over, and no longer ({} are not)", c.pages));
    check(!c.ranges, std::format("queue: ranges in order, against a bit for each place ({} differ)", c.ranges));
    check(!c.stores, std::format("queue: waiting stores are found by their blocks ({} are not)", c.stores));
    // (2026-12-27) the same with batches that go to the queue together (vkhost/fault.h, submit_joined), and each by itself
    g.unlock();
    vkhost::recorder::force(1);
    for (const int most : {4, 2, 0}) {
      vkhost::fault::force_joins(most);
      const vkhost::fault::JoinStats before = vkhost::fault::join_stats();
      const replay::QueueCheck j = replay::queue_check(600);
      const vkhost::fault::JoinStats after = vkhost::fault::join_stats();
      const uint64_t held = after.held - before.held, sent = after.sent - before.sent;
      g.lock();
      check(j.ran && !j.wrong && !j.pages, std::format("queue: 600 batches, up to {} of them in one submission: each reads its own words ({} do not), its pages are marked until it is over ({} are not) {}", most, j.wrong, j.pages, j.why));
      if (vkhost::fault::progress()) check(most ? held > sent && sent * uint64_t(most) >= held : !held, std::format("queue: {} batches went in {} submissions (up to {} may)", held, sent, most));
      g.unlock();
    }
    vkhost::fault::force_joins(-1), vkhost::recorder::force(-1);
    g.lock();
  }
