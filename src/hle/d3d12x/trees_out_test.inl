  {  // trees_out_test.inl (2026-12-29), a part of selftest_park: low graphics builds no trees for rays (trees_out.h)
    const std::string wrong = replay::trees_out_check();
    check(wrong.empty(), "low graphics, no trees for rays:" + wrong);
    const std::string early = replay::left_early_check();
    check(early.empty(), "dispatches of programs that never run, passed over at once:" + early);
    const std::string once = replay::texels_once_check();
    check(once.empty(), "each texel once:" + once);
    const std::string rounds = replay::votes_rounds_check();
    check(rounds.empty(), "votes that lead out of a loop:" + rounds);
    if (auto* const words = static_cast<uint32_t*>(xmem::gpu_alloc(65536, false))) {
      xmem::commit_used(uint64_t(uintptr_t(words)), 65536);
      g.unlock();
      const std::string told = replay::trees_told_check(words);
      g.lock();
      check(told.empty(), "low graphics, the size of a tree that is not built:" + told);
      xmem::gpu_free(words);
    } else check(false, "low graphics, the size of a tree that is not built: no memory");
  }
#include "hle/d3d12x/args_once_test.inl"
